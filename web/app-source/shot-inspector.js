import {pressureTarget, stageColor} from "./shot-profile.js";
import {drawSeries} from "./chart-rendering.js";
import {chartColors, targetStyle} from "./config.js";

export function shotTraces(samples, mask, {intervalMeans = true} = {}) {
  return [
    ["Pressure", samples.pressure, "bar", chartColors.pressure, mask & 16],
    ["Pump request", samples.pump, "%", chartColors.pump, mask & 4, true],
    ["Cup weight", samples.weight, "g", chartColors.weight, true],
    ["Reported flow", samples.flow, "g/s", chartColors.flow, mask & 8],
    ["Temperature", samples.temperature, "°C", chartColors.temperature, mask & 1, intervalMeans],
    ["Heater request", samples.heater, "%", chartColors.heater, mask & 2, true],
  ];
}

// Pick whole shot-clock ticks even when the recording starts before the pump.
function plotTicks({min, max}, origin, divisions) {
  const span = max - min;
  const spacing = Math.max(.001, span / divisions);
  const order = 10 ** Math.floor(Math.log10(spacing));
  const step = [1, 2, 2.5, 5, 10].find(n => n * order >= spacing) * order;
  const ticks = [];
  for (let i = Math.ceil((min - origin) / step); i * step <= max - origin; i++)
    ticks.push(origin + i * step);
  return ticks;
}

function shotTicks(scale, origin, width) {
  return plotTicks(scale, origin, Math.max(2, Math.floor(width / 51)));
}

function traceRange(unit, rows) {
  if (unit === "%") return {yMin: 0, yMax: 100};
  if (unit === "°C") return {};
  const peak = rows.reduce((max, row) => Number.isFinite(row[1]) ? Math.max(max, row[1]) : max, 0);
  const low = rows.reduce((min, row) => Number.isFinite(row[1]) ? Math.min(min, row[1]) : min, 0);
  const step = unit === "bar" ? 3 : unit === "g" ? 5 : 1;
  return {yMin: Math.floor(low), yMax: Math.max(unit === "bar" ? 9 : step, Math.ceil(peak / step) * step)};
}

// Sample timestamps may differ across instruments. Never snap forward to
// uPlot's nearest point or search backwards through a missing interval.
function sampleAt([times, samples], time) {
  let low = 0, high = times.length;
  while (low < high) {
    const middle = (low + high) >>> 1;
    if (times[middle] <= time) low = middle + 1;
    else high = middle;
  }
  return {time: times[low - 1], value: samples[low - 1]};
}

function bindPlot(plot, point, line, selection, inspect, zoom) {
  const area = plot.over;
  area.append(selection, line, point);
  let start = null;
  const x = event => Math.max(0, Math.min(area.clientWidth, event.clientX - area.getBoundingClientRect().left));
  area.addEventListener("pointerdown", event => {
    if (event.button || !event.isPrimary) return;
    start = x(event);
    area.setPointerCapture(event.pointerId);
  });
  area.addEventListener("pointermove", event => {
    if (!event.isPrimary) return;
    const left = x(event);
    if (start !== null) {
      selection.hidden = Math.abs(left - start) < 8;
      selection.style.left = Math.min(start, left) + "px";
      selection.style.width = Math.abs(start - left) + "px";
    } else if (event.pointerType === "mouse") inspect(plot.posToVal(left, "x"));
  });
  area.addEventListener("pointercancel", () => { start = null; selection.hidden = true; });
  area.addEventListener("pointerup", event => {
    if (start === null || !event.isPrimary) return;
    const left = x(event), first = start;
    start = null;
    selection.hidden = true;
    if (Math.abs(left - first) < 8) inspect(plot.posToVal(left, "x"));
    else zoom(plot.posToVal(Math.min(first, left), "x"), plot.posToVal(Math.max(first, left), "x"));
  });
}

export function createShotInspector(document, container) {
  const panels = new Map(), preferences = new Map();
  let shot, phases, end, traces, origin, selected, range, cursor, targets;

  function element(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text) node.textContent = text;
    return node;
  }
  function button(label, action) {
    const node = element("button", "secondary", label);
    node.type = "button";
    node.addEventListener("click", action);
    return node;
  }

  const live = element("div", "live-stage");
  const controls = element("div", "shot-tools");
  const menu = element("details", "shot-stage-menu"), summary = element("summary");
  const choices = element("div", "shot-stage-list");
  menu.append(summary, choices);
  const strip = element("div", "shot-stage-strip");
  const time = element("label", "shot-time", "Cursor");
  const input = element("input");
  input.type = "number";
  input.step = ".001";
  input.placeholder = "—";
  input.setAttribute("aria-label", "Inspect time (s)");
  input.addEventListener("change", () => {
    if (!Number.isFinite(input.valueAsNumber)) return showCursor(null);
    const at = Math.max(0, Math.min(end, input.valueAsNumber + origin));
    input.value = (at - origin).toFixed(3);
    if (range && (at < range[0] || at > range[1])) zoom(0, end);
    showCursor(at);
  });
  time.append(input, element("span", "", "s"));
  const focus = button("Zoom in", () => {
    if (selected) return zoom(selected.start, selected.end);
    const left = Math.max(0, Math.min(end / 2, (cursor ?? end / 2) - end / 4));
    zoom(left, left + end / 2);
  });
  const earlier = button("Earlier", () => pan(-1));
  const later = button("Later", () => pan(1));
  const reset = button("Reset view", () => select(null));
  const actions = element("div", "shot-window");
  actions.append(earlier, reset, later);
  controls.append(menu, focus, time, actions);
  const context = element("div", "shot-context");
  const charts = element("div", "shot-plots");
  const more = element("details", "shot-traces");
  const toggles = element("div");
  more.append(element("summary", "", "More traces"), toggles);
  container.className = "shot-inspection";
  container.replaceChildren(live, controls, context, strip, charts, more);

  function zoom(left, right) {
    if (right <= left) return;
    range = left <= 0 && right >= end ? null : [left, right];
    if (cursor < left || cursor > right) cursor = null;
    render();
  }
  function pan(direction) {
    const width = range[1] - range[0];
    const left = Math.max(0, Math.min(end - width, range[0] + direction * width / 2));
    zoom(left, left + width);
  }
  function select(phase) {
    menu.open = false;
    selected = phase;
    range = null;
    if (!phase || cursor < phase.start || cursor >= phase.end) cursor = null;
    render();
  }

  function showReading(panel, plot) {
    const {host, point, line, value, stamp, unit} = panel;
    line.hidden = point.hidden = cursor == null;
    value.textContent = stamp.textContent = "";
    if (cursor == null) return;
    line.style.left = plot.valToPos(cursor, "x") + "px";
    const sample = sampleAt(host.chartConfig.series[0].values, cursor);
    const missing = !Number.isFinite(sample.value);
    const stale = !missing && cursor - sample.time > (shot.binned ? shot.binSeconds : 1);
    point.hidden = missing || stale || sample.time < plot.scales.x.min;
    if (!point.hidden) {
      point.style.left = plot.valToPos(sample.time, "x") + "px";
      point.style.top = plot.valToPos(sample.value, "y") + "px";
    }
    const precision = unit === "bar" ? 3 : unit === "%" ? 0 : 2;
    value.textContent = missing || stale ? "—" : sample.value.toFixed(precision) + " " + unit;
    if (!missing) stamp.textContent = (stale ? "stale · " : shot.binned ? "bin " : "at ") +
      (sample.time - origin).toFixed(3) + " s";
  }

  function showCursor(at) {
    cursor = at;
    if (document.activeElement !== input || at == null)
      input.value = at == null ? "" : (at - origin).toFixed(3);
    const phase = cursorPhase();
    const parts = [];
    if (phase && phase !== selected) parts.push(stageLabel(phase));
    const pump = shot.stage_definitions?.[phase?.index]?.pump;
    if (pump?.target === "time" && Number.isFinite(pump.output_g)) parts.push(pump.output_g + " g goal");
    const pressure = panels.get("Pressure");
    const target = targets.get(phase);
    const measured = shot.pressureTargets;
    let legend = measured ? "Pressure target" : "Estimated target";
    if (at != null && target) legend += " " + target(at).toFixed(2) + " bar";
    if (measured && at != null && !pressure.section.hidden) {
      const trace = pressure.host.chartConfig.series.find(item => item.label === "Pressure target");
      const sample = trace && sampleAt(trace.values, at);
      if (Number.isFinite(sample?.value) && at - sample.time <= shot.binSeconds &&
          phase && sample.time >= phase.start && sample.time <= phase.end + .0005)
        legend += " " + sample.value.toFixed(1) + " bar";
    }
    pressure.note.textContent = legend;
    context.textContent = parts.join(" · ");
    for (const panel of panels.values())
      if (!panel.section.hidden) showReading(panel, panel.host.chart);
  }

  function cursorPhase() {
    return cursor == null ? selected : phases.find(p => p.start <= cursor &&
      (cursor < p.end || (shot.active_stage && p.index === shot.active_stage.index && cursor <= p.end + .0005)));
  }

  function stageLabel(phase) {
    return Number.isInteger(phase.index) ?
      (phase.index + 1) + "/" + shot.recipe.stage_count + " " + phase.label : phase.label;
  }

  function stageBand(phase) {
    const focus = selected ? selected === phase :
      shot.active_stage && shot.active_stage.index === phase.index;
    return focus ? {...phase, background: phase.color + "3d"} : phase;
  }

  function renderStages(left, right) {
    const duration = phase => (phase.end - phase.start).toFixed(3) + " s";
    summary.textContent = selected ? stageLabel(selected) + " · " + duration(selected) : "All stages";
    choices.replaceChildren(button("All stages", () => select(null)));
    strip.replaceChildren();
    for (const phase of phases) {
      const label = stageLabel(phase);
      const choice = button(label, () => select(phase));
      choice.style.borderInlineStart = "4px solid " + phase.color;
      if (selected === phase) choice.style.backgroundColor = stageBand(phase).background;
      choice.append(element("span", "", duration(phase)));
      choice.setAttribute("aria-pressed", String(selected === phase));
      choices.append(choice);
      if ((phase.end <= left && phase.start < left) || phase.start >= right) continue;
      const segment = button("", () => select(phase));
      segment.style.color = phase.color;
      segment.title = label + " · " + duration(phase);
      segment.setAttribute("aria-label", segment.title);
      segment.setAttribute("aria-pressed", String(selected === phase));
      const start = Math.max(phase.start, left);
      segment.style.left = 100 * (start - left) / (right - left) + "%";
      segment.style.width = 100 * (Math.min(phase.end, right) - start) / (right - left) + "%";
      segment.dataset.kind = phase.unknown ? "unknown" : phase.outside ? "phase" : "stage";
      if (shot.active_stage && phase.index === shot.active_stage.index)
        segment.setAttribute("aria-current", "step");
      // Earlier subpixel markers must remain on top of the next stage.
      segment.style.zIndex = selected === phase ? phases.length + 1 : phases.length - strip.children.length;
      strip.append(segment);
    }
    menu.hidden = strip.hidden = !phases.length;
    focus.hidden = !!range;
    focus.textContent = selected ? "Zoom to stage" : "Zoom in";
    focus.disabled = !!selected && selected.end <= selected.start;
    actions.hidden = !range;
    earlier.disabled = left <= 0;
    later.disabled = right >= end;
  }

  function makePanel(label, unit, color) {
    const section = element("section", "shot-trace");
    const heading = element("div", "trace-heading");
    const host = element("div", "time-chart");
    const value = element("output"), stamp = element("small");
    const title = element("h3", "", label);
    const note = element("span", "trace-note");
    heading.append(title, value, stamp, note);
    section.append(heading, host);
    charts.append(section);
    section.style.color = color;
    const point = element("span", "sample-point"), line = element("span", "sample-line");
    const selection = element("span", "sample-selection");
    selection.hidden = line.hidden = point.hidden = true;
    const panel = {section, host, value, stamp, unit, point, line, title, note, selection};
    if (label !== "Pressure" && label !== "Cup weight") {
      const toggle = element("label", "", label), check = element("input");
      check.type = "checkbox";
      check.addEventListener("change", () => { preferences.set(label, check.checked); render(); });
      toggle.append(check);
      toggles.append(toggle);
      Object.assign(panel, {toggle, check});
    }
    return panel;
  }

  function render() {
    const [left, right] = range || [0, end];
    renderStages(left, right);
    const bands = phases.map(stageBand);
    const overlays = [];
    if (shot.pressureTargets?.some(row => Number.isFinite(row[1])))
      overlays.push({label: "Pressure target", ...targetStyle, rows: shot.pressureTargets});
    for (const [phase, target] of targets) {
      if (phase.end <= phase.start) continue;
      const rows = Array.from({length: 33}, (_, i) => {
        const at = phase.start + (phase.end - phase.start) * i / 32;
        return [at, target(at)];
      });
      overlays.push({label: "Estimated pressure target", ...targetStyle, rows});
    }
    let optional = false;
    for (const [label, rows, unit, color, enabled, stepped] of traces) {
      const panel = panels.get(label) || makePanel(label, unit, color);
      panels.set(label, panel);
      if (panel.toggle) {
        optional ||= !!enabled;
        panel.toggle.hidden = !enabled;
        panel.check.checked = preferences.get(label) ?? (label === "Pump request" && !!selected);
      }
      panel.section.hidden = !enabled || panel.check?.checked === false;
      if (panel.section.hidden) continue;
      const pressure = label === "Pressure";
      panel.title.textContent = label + " · " + unit;
      panel.note.textContent = pressure && overlays.length ? overlays[0].label :
        !shot.binned && (unit === "°C" || label === "Heater request") ? "Interval average" : "";
      panel.note.hidden = !panel.note.textContent;
      const host = panel.host;
      drawSeries(host, rows, null, color, {unit, primaryLabel: label, stepped,
        overlays: pressure ? overlays : [], ...traceRange(unit, pressure ? rows.concat(...overlays.map(o => o.rows)) : rows),
        // A newly created plot can still have the previous width during
        // its first axis pass. Use the shared strip for every panel.
        xMin: left, xMax: right, xSplits: plot => shotTicks(plot.scales.x, origin, strip.clientWidth || charts.clientWidth - 60),
        timeLabel: at => +((at - origin).toFixed(3)) + " s",
        inspector: {resize: plot => showReading(panel, plot)},
        phases: bands});
      if (host.chart.over && panel.area !== host.chart.over) {
        panel.area = host.chart.over;
        bindPlot(host.chart, panel.point, panel.line, panel.selection, at => {
          if (document.activeElement !== input) showCursor(at);
        }, zoom);
      }
    }
    more.hidden = !optional;
    showCursor(cursor);
  }

  function inspect(recording, intervals, span, series) {
    if (shot?.id !== recording.id) {
      selected = range = cursor = null;
      menu.open = false;
    }
    shot = recording;
    phases = intervals;
    end = Math.max(.001, span);
    traces = series;
    origin = (shot.start_monotonic_us - (shot.requested_monotonic_us || shot.start_monotonic_us)) / 1e6;
    input.min = (-origin).toFixed(3);
    input.max = (end - origin).toFixed(3);
    if (selected) selected = phases.find(p => p.index === selected.index && p.start === selected.start);
    targets = new Map();
    if (!shot.pressureTargets) for (const phase of phases) {
      const target = pressureTarget(shot, phase, traces[0][1], origin);
      if (target) targets.set(phase, target);
    }
    const stage = shot.active_stage;
    live.hidden = !stage;
    if (stage) {
      const progress = element("div", "live-stage-progress");
      for (let i = 0; i < stage.count; ++i) {
        const segment = element("span", i < stage.index ? "complete" : i === stage.index ? "active" : "");
        segment.style.color = stageColor(i);
        segment.title = shot.stage_definitions?.[i]?.name || "Stage " + (i + 1);
        if (i === stage.index && Number.isFinite(stage.fraction)) {
          segment.style.setProperty("--progress", Math.max(0, Math.min(1, stage.fraction)) * 100 + "%");
          segment.classList.add("measured");
        }
        progress.append(segment);
      }
      const definition = shot.stage_definitions?.[stage.index];
      const name = definition?.name || "Stage " + (stage.index + 1);
      const unit = {water_flow: "mL/s inlet", drive: "%", time: "g/s cup"}[stage.pump] || stage.target_unit;
      const reading = stage.pump === "off" ? "Pump off" :
        stage.pump === "time" && Number.isFinite(definition?.pump?.output_g) ? definition.pump.output_g + " g goal" :
        Number.isFinite(stage.target) ? stage.target.toFixed(2) + " " + unit + " target" : "";
      const active = phases.find(p => p.index === stage.index);
      const fraction = Number.isFinite(stage.fraction) ?
        Math.round(100 * Math.max(0, Math.min(1, stage.fraction))) + "%" :
        active ? (active.end - active.start).toFixed(1) + " s" : "";
      live.replaceChildren(element("strong", "", [name, (stage.index + 1) + "/" + stage.count,
        fraction, reading].filter(Boolean).join(" · ")), progress);
    }
    render();
  }

  // Share the data and visible window, independent of the screen's
  // pixel density or whether the older combined charts have been opened.
  inspect.shareView = id => {
    if (!shot || shot.id !== id) throw new Error("Wait for the selected shot to load.");
    const [min, max] = range || [0, end];
    const current = cursorPhase();
    return {min, max, origin, cursor, interrupted: shot.status === "interrupted",
      ticks: width => shotTicks({min, max}, origin, width),
      phases: phases.filter(p => p.start < max && (p.end > min || p.start === min))
        .map(p => ({...stageBand(p), label: stageLabel(p), selected: selected === p, current: current === p})),
      plots: [...panels.values()].filter(panel => !panel.section.hidden).map(panel => {
        const {host, title, value, stamp, note} = panel;
        const {min, max} = host.chart.scales.y;
        const series = host.chartConfig.series;
        const sample = cursor == null || panel.point.hidden ? null : sampleAt(series[0].values, cursor);
        return {title: title.textContent, reading: value.textContent, stamp: stamp.textContent,
          yTicks: plotTicks({min, max}, 0, 5),
          note: note.hidden ? "" : note.textContent, min, max, sample,
          series: series.filter((item, index) => !index || item.values[1].some(Number.isFinite))};
      })};
  };
  return inspect;
}
