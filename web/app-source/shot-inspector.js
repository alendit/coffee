import {pressureTarget} from "./shot-profile.js";
import {drawSeries} from "./chart-rendering.js";

export function createShotInspector(document, container) {
  const panels = new Map();
  let inspectedShot, selectedPhase, windowRange, selectedTime, moreOpen = false;
  function inspect(shot, phases, end, traces) {
    if (shot.binned && inspectedShot === shot.id && container.contains?.(document.activeElement) &&
        document.activeElement?.type === "number") return;
    if (inspectedShot !== shot.id) { selectedPhase = null; windowRange = null; selectedTime = null; }
    if (selectedPhase) selectedPhase = phases.find(p => p.index === selectedPhase.index &&
      p.start === selectedPhase.start) || null;
    inspectedShot = shot.id;
    const strip = document.createElement("div");
    strip.className = "shot-stage-strip";
    const select = phase => {
      selectedPhase = phase;
      selectedTime = null;
      windowRange = phase ? [phase.start, phase.end] : null;
      inspect(shot, phases, end, traces);
    };
    for (const phase of phases) {
      const button = document.createElement("button");
      button.textContent = phase.label;
      button.title = phase.label + " · " + (phase.end - phase.start).toFixed(3) + " s";
      button.style.flexGrow = String(Math.max(.01, phase.end - phase.start));
      button.setAttribute("aria-label", button.title);
      button.setAttribute("aria-pressed", String(selectedPhase === phase));
      button.addEventListener("click", () => select(phase));
      strip.append(button);
    }
    const reset = document.createElement("button");
    reset.textContent = "Reset view";
    reset.addEventListener("click", () => select(null));
    container.replaceChildren(strip, reset);
    if (shot.active_stage) {
      const current = document.createElement("strong"), stage = shot.active_stage;
      const progress = document.createElement("div");
      progress.className = "live-stage-progress";
      for (let i = 0; i < stage.count; ++i) {
        const segment = document.createElement("span");
        segment.className = i < stage.index ? "complete" : i === stage.index ? "active" : "";
        segment.title = shot.stage_definitions?.[i]?.name || "Stage " + (i + 1);
        progress.append(segment);
      }
      container.append(progress);
      const name = shot.stage_definitions?.[stage.index]?.name || "Stage " + (stage.index + 1);
      current.textContent = name + " · " + (stage.index + 1) + "/" + stage.count +
        (Number.isFinite(stage.fraction) ? " · " + Math.round(100 * Math.max(0, Math.min(1, stage.fraction))) + "%" : "") +
        (stage.pump === "time" && Number.isFinite(shot.stage_definitions?.[stage.index]?.pump?.output_g) ?
          " · goal " + shot.stage_definitions[stage.index].pump.output_g + " g" :
          Number.isFinite(stage.target) ? " · target " + stage.target.toFixed(2) + " " + stage.target_unit : "");
      container.append(current);
    }
    for (const [caption, direction] of [["Earlier", -1], ["Later", 1]]) {
      const button = document.createElement("button");
      button.textContent = caption;
      button.addEventListener("click", () => {
        const plot = [...panels.values()].find(panel => !panel.section.hidden)?.chart.chart;
        if (!plot) return;
        const {min, max} = plot.scales.x, width = max - min;
        const left = Math.max(0, Math.min(end - width, min + direction * width / 2));
        windowRange = [left, left + width];
        inspect(shot, phases, end, traces);
      });
      container.append(button);
    }
    const origin = (shot.start_monotonic_us - (shot.requested_monotonic_us || shot.start_monotonic_us)) / 1e6;
    const timeLabel = document.createElement("label"), timeInput = document.createElement("input");
    timeLabel.textContent = "Inspect time (s) ";
    timeInput.type = "number";
    timeInput.step = ".001";
    timeInput.min = String(-origin);
    timeInput.max = String(end - origin);
    timeInput.value = Number.isFinite(selectedTime) ? (selectedTime - origin).toFixed(3) : "";
    timeInput.addEventListener("change", () => {
      if (!Number.isFinite(timeInput.valueAsNumber)) return;
      selectedTime = Math.max(0, Math.min(end, timeInput.valueAsNumber + origin));
      for (const {chart} of panels.values()) {
        const plot = chart.chart;
        if (plot) plot.setCursor({left: plot.valToPos(selectedTime, "x"), top: 0});
      }
    });
    timeLabel.append(timeInput);
    container.append(timeLabel);
    const targets = [];
    for (const phase of phases) {
      const target = pressureTarget(shot, phase, traces[0][1], origin);
      if (!target || phase.end <= phase.start) continue;
      const points = [];
      for (let i = 0; i <= 32; ++i) {
        const time = phase.start + (phase.end - phase.start) * i / 32;
        points.push([time, target(time)]);
      }
      targets.push({label: "Estimated pressure target", stroke: "#798793", dash: [4, 3], rows: points});
    }
    if (selectedPhase) {
      const label = document.createElement("strong");
      label.textContent = selectedPhase.label + " · " + (selectedPhase.end - selectedPhase.start).toFixed(3) + " s";
      container.append(label);
    }
    const more = document.createElement("details"), summary = document.createElement("summary");
    summary.textContent = "More traces";
    more.append(summary);
    more.open = moreOpen;
    more.addEventListener("toggle", () => { if (more.isConnected) moreOpen = more.open; });
    for (const [label, rows, unit, color, visible, stepped] of traces) {
      let panel = panels.get(label);
      if (!panel) {
        const section = document.createElement("section"), title = document.createElement("h3");
        const chart = document.createElement("div"), readout = document.createElement("output");
        title.textContent = label === "Heater request" && !shot.binned ? "Heater request · interval average" :
          label === "Temperature" && !shot.binned ? "Temperature · interval average" : label;
        chart.className = "time-chart";
        section.append(title, chart, readout);
        panel = {section, chart, readout};
        panels.set(label, panel);
      }
      (label === "Pressure" || label === "Cup weight" || label === "Pump request" && selectedPhase ?
        container : more).append(panel.section);
      panel.section.hidden = !visible;
      if (!visible) continue;
      drawSeries(panel.chart, rows, null, color, {unit, primaryLabel: label, stepped,
        overlays: label === "Pressure" ? targets : [],
        precision: unit === "bar" ? 3 : unit === "%" ? 0 : 2,
        xMin: windowRange?.[0] ?? 0, xMax: windowRange?.[1] ?? end,
        syncKey: container.id, alignTimeAxes: true, sampleTimes: true, binned: shot.binned,
        rememberZoom: (min, max) => { windowRange = [min, max]; },
        targetAt: time => {
          const phase = phases.find(p => p.start <= time && time < p.end);
          if (!phase) return null;
          const fn = pressureTarget(shot, phase, traces[0][1], origin);
          return fn ? "estimated target " + fn(time).toFixed(2) + " bar" : null;
        },
        phases: selectedPhase ? [selectedPhase] : phases, readout: panel.readout,
        timeLabel: t => (t - origin).toFixed(3) + " s", readoutOnHover: true});
    }
    container.append(more);
  }
  return inspect;
}
