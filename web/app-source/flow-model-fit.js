import {expandColumnRecording} from "./recording-expansion.js";
import {drawSeries} from "./chart-rendering.js";

// Replay the native pump_flow_model.hpp curve with the saved calibration.
function flowModel(snapshot) {
  const settings = snapshot?.settings;
  const curve = settings?.flow_curve_cg_s;
  if (!snapshot?.flow_model_flow_valid || !snapshot.flow_model_pressure_valid ||
      !Array.isArray(curve) || curve.length !== 10 ||
      !curve.every(value => Number.isFinite(value) && value >= 0)) {
    throw new Error("Both pump calibration curves are needed to evaluate flow.");
  }
  const envelope = [0];
  for (const value of curve) envelope.push(Math.max(envelope.at(-1), value / 100));
  const maximum = envelope.at(-1), limit = settings.max_pressure_mbar;
  const exponent = settings.drive_exponent, coefficient = settings.pressure_coefficient_per_bar;
  if (!(maximum > 0) || !Number.isInteger(limit) || limit < 1000 || limit > 12000 ||
      !Number.isFinite(exponent) || exponent <= 0 || !Number.isFinite(coefficient) ||
      !Number.isFinite(settings.delay_ms) || settings.delay_ms < 0) {
    throw new Error("The controller has no usable flow model.");
  }
  return {limit, delayUs: settings.delay_ms * 1000, predict(drive, pressure) {
    const i = Math.min(9, Math.floor(drive / 10));
    const free = envelope[i] + (drive / 10 - i) * (envelope[i + 1] - envelope[i]);
    return maximum * Math.pow(free / maximum, exponent) * Math.exp(-coefficient * pressure / 1000);
  }};
}

function byTime(a, b) { return a.received_us - b.received_us; }

// V1 decision layout in pump_flow_debug.h. The optional flow-error tail
// does not change the scale reading or the learner-update flag.
async function readLearnerUpdates(runShotOperation, id, wanted) {
  const readings = [];
  let offset = 0, ended = false;
  for (;;) {
    const readPage = () => runShotOperation("flow-debug", [id, offset], wanted);
    let page;
    try { page = await readPage(); }
    catch (error) {
      if (!wanted() || (error.status && ![502, 503, 504].includes(error.status))) throw error;
      page = await readPage();
    }
    if (!wanted()) return null;
    if (page?.shot_id !== id || page.error || page.offset !== offset || !Array.isArray(page.records) ||
        page.records.length > 32 || page.next_offset !== offset + page.records.length ||
        typeof page.eof !== "boolean" || (!page.eof && !page.records.length)) {
      throw new Error("Incomplete flow capture.");
    }
    for (const record of page.records) {
      if (ended || record.sequence !== offset || record.version !== 1 ||
          ![1, 2, 3, 4].includes(record.kind) || (record.kind === 1) !== (offset === 0)) {
        throw new Error("Invalid flow capture.");
      }
      ++offset;
      ended = record.kind === 4;
      if (record.kind !== 2) continue;
      const hex = record.payload_hex;
      if (typeof hex !== "string" || ![148, 152, 180].includes(hex.length) || !/^[0-9a-f]+$/i.test(hex)) {
        throw new Error("Invalid flow decision.");
      }
      const bytes = Uint8Array.from(hex.match(/../g), byte => parseInt(byte, 16));
      const row = new DataView(bytes.buffer);
      if (row.getUint16(0, true) !== 1 || row.getUint32(4, true) !== record.sequence) {
        throw new Error("Invalid flow decision.");
      }
      const flags = row.getUint16(2, true);
      const scaleValid = flags & (1 << 1), learnerUpdated = flags & (1 << 6);
      if (learnerUpdated && scaleValid) {
        readings.push({received_us: Number(row.getBigUint64(36, true)),
          reported_flow_cg_s: row.getInt32(52, true)});
      }
    }
    if (page.eof) {
      if (offset && !ended) throw new Error("Incomplete flow capture.");
      return offset ? readings.sort(byTime) : null;
    }
  }
}

// The archive averages pressure by machine interval. Use the same one-second
// interpolation limit as tools/seed_pump_flow_model.py, preserving sensor gaps.
function pressureReader(events) {
  const samples = events.filter(e => e.kind === "sample" && Number.isFinite(e.received_us)).sort(byTime);
  const gaps = events.filter(e => e.kind === "quality").map(e => [
    e.loss_first_received_us ?? e.received_us, e.loss_last_received_us ?? e.received_us,
  ]).sort((a, b) => a[0] - b[0]);
  let next = 0, gap = 0;
  const valid = e => e && e.pressure_valid === true && e.has_filtered_pressure === true &&
    !e.quality_flags && Number.isFinite(e.filtered_pressure_millibar) && e.filtered_pressure_millibar >= 0;
  return time => {
    while (next < samples.length && samples[next].received_us < time) ++next;
    const right = samples[next];
    const left = right?.received_us === time ? right : samples[next - 1];
    if (!valid(left) || !valid(right) || left.generation !== right.generation ||
        left.calibration_version !== right.calibration_version) return null;
    while (gap < gaps.length && gaps[gap][1] < left.received_us) ++gap;
    if (gap < gaps.length && gaps[gap][0] <= right.received_us) return null;
    const span = right.received_us - left.received_us;
    if (span > 1000000) return null;
    if (!span) return left.filtered_pressure_millibar;
    return left.filtered_pressure_millibar + (time - left.received_us) / span *
      (right.filtered_pressure_millibar - left.filtered_pressure_millibar);
  };
}

function addPredictionErrors(bands, model, data, learnerReadings) {
  const shot = data.shot;
  const brewStart = shot.normal_brew_start_us ?? shot.start_monotonic_us;
  if (![brewStart, shot.end_monotonic_us].every(Number.isFinite)) return 0;
  const pressureAt = pressureReader(data.pressure_events.items);
  const machine = data.samples.items.filter(s =>
    Number.isFinite(s?.interval_start_us) && Number.isFinite(s.interval_end_us));
  let interval = 0, count = 0;
  for (const event of learnerReadings) {
    if (event.reported_flow_cg_s < 0) continue;
    const source = event.received_us - model.delayUs;
    if (source < brewStart || event.received_us > shot.end_monotonic_us) continue;
    while (interval < machine.length && machine[interval].interval_end_us < source) ++interval;
    const sample = machine[interval], drive = sample?.pump_strength_percent;
    if (!Number.isFinite(drive) || drive < 0 || drive > 100 || sample.quality_flags ||
        !(sample.interval_start_us <= source && source <= sample.interval_end_us)) continue;
    const pressure = pressureAt(source);
    if (pressure === null || pressure > model.limit) continue;
    const observed = event.reported_flow_cg_s / 100;
    const band = bands[Math.min(bands.length - 1, Math.floor(pressure / 1000))];
    band.error += Math.abs(model.predict(drive, pressure) - observed);
    band.observed += observed;
    ++band.count;
    ++count;
  }
  return count;
}

const absoluteError = band => band.count ? band.error / band.count : null;
const relativeError = band => band.observed > 0 ? 100 * band.error / band.observed : null;

function targetFlowTrace(shot, scaleEvents) {
  const recipe = shot.recipe;
  if (!(recipe?.target_output_g > 0 && recipe.target_time_s > 0)) return null;
  // The recipe clock starts after bloom. Compare at the scale's observation time.
  const start = shot.normal_brew_start_us ?? shot.bloom_end_us ??
    (recipe.preinfusion_enabled ? null : shot.start_monotonic_us);
  if (!Number.isFinite(start) || !Number.isFinite(shot.end_monotonic_us) || start >= shot.end_monotonic_us) return null;
  const target = recipe.target_output_g / recipe.target_time_s;
  const rows = [];
  for (const e of scaleEvents) {
    if (e.received_us < start || e.received_us > shot.end_monotonic_us) continue;
    const valid = e.kind === "sample" && !e.quality_flags && Number.isFinite(e.reported_flow_cg_s);
    rows.push([(e.received_us - start) / 1e6, valid ? e.reported_flow_cg_s / 100 - target : null]);
  }
  return rows.some(row => row[1] !== null) ? {shot, rows} : null;
}

function drawPressureErrors(byId, bands, limit) {
  const maxBar = limit / 1000;
  const upper = i => Math.min(i + 1, maxBar);
  const barLabel = bar => Number(bar.toFixed(2)) + " bar";
  const cursorLabel = bar => {
    const i = Math.min(Math.floor(bar), bands.length - 1);
    return i + "–" + upper(i) + " bar · " + bands[i].count + " samples";
  };
  const xSplits = plot => {
    const step = Math.ceil(maxBar / (plot.width < 480 ? 3 : 6));
    const ticks = [];
    for (let bar = 0; bar <= maxBar - step / 2; bar += step) ticks.push(bar);
    return [...ticks, maxBar];
  };
  for (const [id, label, unit, color, metric] of [
    ["absolute", "Mean absolute error", "g/s", "#54768b", absoluteError],
    ["relative", "Relative error", "%", "#825d83", relativeError],
  ]) {
    const rows = bands.map((band, i) => [(i + upper(i)) / 2, metric(band)]);
    drawSeries(byId("flow-fit-" + id), rows, null, color, {
      xMin: 0, xMax: maxBar, yMin: 0, unit, points: true, primaryLabel: label,
      timeLabel: barLabel, xSplits, cursorLabel, readoutOnHover: true, readout: byId("flow-fit-" + id + "-value"),
    });
  }
}

function drawTargetErrors(host, traces) {
  const colors = ["#456f8b", "#976138", "#417a61", "#875d8e", "#9c4a55",
    "#487d80", "#766438", "#586197", "#896d64", "#62723e"];
  const stamp = new Intl.DateTimeFormat("en-GB", {timeZone: "Europe/Berlin",
    day: "numeric", month: "short", hour: "2-digit", minute: "2-digit", hourCycle: "h23"});
  const series = traces.map(({shot, rows}, i) => ({
    label: Number.isFinite(shot.start_utc_us) ? stamp.format(shot.start_utc_us / 1000) : shot.id.slice(0, 8),
    rows, stroke: colors[i], points: rows.length === 1,
  }));
  const [first, ...others] = series;
  drawSeries(host, first.rows, 0, first.stroke, {
    xMin: 0, xMax: Math.max(...series.map(s => s.rows.at(-1)[0])),
    unit: "g/s", primaryLabel: first.label, points: first.points, overlays: others,
    legend: true, targetLabel: "On target", xAxisLabel: "Seconds from normal brew start",
    timeLabel: s => Number(s.toFixed(1)) + " s",
  });
}

export function createFlowModelFit({api, byId, controller, runShotOperation,
    shotPageSize, targetFlow}) {
  const parent = byId("target-flow-settings"), section = byId("flow-fit-settings"), status = byId("flow-fit-status");
  const chart = byId("flow-fit-chart"), timeFigure = byId("flow-target-figure");
  const isOpen = () => parent.open && section.open && !byId("settings-view").hidden;
  const captureCache = new Map();
  let visible = false, generation = 0, renderedKey = null;

  async function sync() {
    const open = !!isOpen();
    if (visible === open) return;
    visible = open;
    const token = ++generation;
    if (!open) return;
    const wanted = () => token === generation && isOpen();
    const {snapshot, modelRefreshNeeded} = targetFlow.state();
    const history = controller.state?.data_plane?.shot_history_revision ?? controller.shotHistoryRevision;
    const keyFor = model => model?.runtime_id && Number.isInteger(model.revision) && Number.isInteger(history) ?
      [model.runtime_id, model.revision, model.flow_model_revision, history].join("/") : null;
    if (renderedKey && !modelRefreshNeeded && keyFor(snapshot) === renderedKey) return;
    renderedKey = null;
    chart.hidden = true;
    timeFigure.hidden = true;
    status.textContent = "Reading recent shots…";
    try {
      let model, modelError, key;
      try {
        const current = snapshot?.settings?.flow_curve_cg_s && !modelRefreshNeeded ?
          snapshot : (await api("/v1/auto-flow")).value;
        model = flowModel(current);
        key = keyFor(current);
      } catch (error) { modelError = error.message; }
      if (!wanted()) return;
      const ids = new Set();
      let offset = 0;
      while (ids.size < 10) {
        const limit = Math.min(shotPageSize, 10 - ids.size);
        const page = await runShotOperation("page", [offset, limit], wanted);
        if (!wanted()) return;
        if (page?.offset !== offset || !Array.isArray(page.items) || page.items.length > limit ||
            page.next_offset !== offset + page.items.length || typeof page.eof !== "boolean" ||
            (!page.eof && !page.items.length)) throw new Error("Invalid shot history page.");
        for (const shot of page.items) {
          if (shot?.id && Number.isFinite(shot.end_monotonic_us)) ids.add(shot.id);
        }
        if (page.eof) break;
        offset = page.next_offset;
      }
      for (const id of captureCache.keys()) if (!ids.has(id)) captureCache.delete(id);
      const traces = [];
      const bands = Array.from({length: model ? Math.ceil(model.limit / 1000) : 0},
        () => ({error: 0, observed: 0, count: 0}));
      const complete = page => page?.eof === true && page.offset === 0 &&
        Array.isArray(page.items) && page.next_offset === page.items.length;
      let contributing = 0, read = 0, unreadable = 0, missingCaptures = 0, failedCaptures = 0;
      for (const id of ids) {
        status.textContent = "Reading shot " + (++read) + " of " + ids.size + "…";
        let data;
        try {
          const response = await runShotOperation("recording", [id], wanted);
          if (!wanted()) return;
          data = expandColumnRecording(response);
          if (data?.shot?.id !== id) throw new Error("Invalid shot recording.");
          if (complete(data.scale_events)) {
            const scale = data.scale_events.items.filter(e => Number.isFinite(e.received_us)).sort(byTime);
            const trace = targetFlowTrace(data.shot, scale);
            if (trace) {
              traces.push(trace);
              timeFigure.hidden = false;
              drawTargetErrors(byId("flow-target-time"), traces);
            }
          }
          if (data.error || ![data.samples, data.scale_events, data.pressure_events].every(complete)) ++unreadable;
        } catch (error) {
          if (!wanted()) return;
          ++unreadable;
          continue;
        }
        if (!model || !complete(data.samples) || !complete(data.pressure_events) ||
            !data.samples.items.length || !data.pressure_events.items.length) continue;
        status.textContent = "Reading learner updates · shot " + read + " of " + ids.size + "…";
        try {
          const readings = captureCache.get(id) ?? await readLearnerUpdates(runShotOperation, id, wanted);
          if (!wanted()) return;
          if (readings === null) { ++missingCaptures; continue; }
          captureCache.set(id, readings);
          if (addPredictionErrors(bands, model, data, readings)) {
            ++contributing;
            chart.hidden = false;
            drawPressureErrors(byId, bands, model.limit);
          }
        } catch (error) {
          if (!wanted()) return;
          ++failedCaptures;
        }
      }
      if (unreadable && unreadable === ids.size && !traces.length && !contributing) {
        status.textContent = "Could not read the shot recordings. Reopen to retry.";
        return;
      }
      const total = bands.reduce((sum, band) => ({count: sum.count + band.count,
        error: sum.error + band.error, observed: sum.observed + band.observed}),
        {count: 0, error: 0, observed: 0});
      const relative = relativeError(total);
      status.textContent = total.count ? total.count + " scale readings at decisions reporting learner updates · " +
        contributing + " of " + ids.size + " shots · " + absoluteError(total).toFixed(2) + " g/s mean absolute error" +
        (relative === null ? " · relative error unavailable" : " · " + relative.toFixed(1) + "% relative error") :
        (ids.size ? modelError || "No comparable readings at learner updates in the last " + ids.size + " shots." :
          "No finished shots in history.");
      if (unreadable) status.textContent += " Could not read " + unreadable +
        (unreadable === 1 ? " recording." : " recordings.") + " Reopen to retry.";
      if (missingCaptures) status.textContent += " No flow capture for " + missingCaptures +
        (missingCaptures === 1 ? " shot." : " shots.");
      if (failedCaptures) status.textContent += " Could not read " + failedCaptures +
        (failedCaptures === 1 ? " flow capture." : " flow captures.") + " Reopen to retry.";
      if (!traces.length && ids.size) status.textContent += " No measured flow with a recipe target.";
      if (!unreadable && !failedCaptures && !missingCaptures && !modelError) renderedKey = key;
    } catch (error) {
      if (wanted()) status.textContent = error.message + " Reopen to retry.";
    }
  }

  parent.addEventListener("toggle", sync);
  section.addEventListener("toggle", sync);
  return {sync};
}
