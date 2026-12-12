import {GRAPH_SERIES} from "./config.js";
import {recordedPhases, pressureTarget} from "./shot-profile.js";
import {drawSeries} from "./chart-rendering.js";

export function createRecordingDetails(dependencies) {
  const {byId, document, graphSettings, secondsText, setAttributeIfChanged, setIfChanged, shotScaleCaptureOpen} = dependencies;
    const panels = new Map();
    let inspectedShot, selectedPhase;
    function inspect(shot, phases, end, traces) {
      const container = byId("shot-inspector");
      if (inspectedShot !== shot.id) selectedPhase = null;
      inspectedShot = shot.id;
      const strip = document.createElement("div");
      strip.className = "shot-stage-strip";
      const select = phase => {
        selectedPhase = phase;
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
      const origin = (shot.start_monotonic_us - (shot.requested_monotonic_us || shot.start_monotonic_us)) / 1e6;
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
      for (const [label, rows, unit, color, visible, stepped] of traces) {
        let panel = panels.get(label);
        if (!panel) {
          const section = document.createElement("section"), title = document.createElement("h3");
          const chart = document.createElement("div"), readout = document.createElement("output");
          title.textContent = label;
          chart.className = "time-chart";
          section.append(title, chart, readout);
          panel = {section, chart, readout};
          panels.set(label, panel);
        }
        container.append(panel.section);
        panel.section.hidden = !visible;
        if (!visible) continue;
        drawSeries(panel.chart, rows, null, color, {unit, primaryLabel: label, stepped,
          overlays: label === "Pressure" ? targets : [],
          precision: unit === "bar" ? 3 : unit === "%" ? 0 : 2,
          xMin: selectedPhase?.start ?? 0, xMax: selectedPhase?.end ?? end,
          syncKey: "stored-shot", alignTimeAxes: true, sampleTimes: true,
          phases: selectedPhase ? [selectedPhase] : phases, readout: panel.readout,
          timeLabel: t => (t - origin).toFixed(3) + " s", readoutOnHover: true});
      }
    }
    function renderRecordingDetails(shot) {
      const recipe = shot.recipe || {};
      const started = Number.isFinite(shot.start_utc_us) ?
        new Date(shot.start_utc_us / 1000).toLocaleString() : "UTC time unavailable";
      const list = byId("shot-recording-details");
      list.replaceChildren();
      for (const [label, value] of [
        ["Shot ID", shot.id], ["Started", started], ["Status", shot.status || "unknown"],
        ["Recipe", recipe.name || shot.recipe_id || "unspecified"],
        ["Recipe revision", shot.recipe_revision || 0], ["Runtime", shot.runtime_id || "unknown"],
        ["Firmware", shot.firmware_revision || "unknown"], ["Profile", shot.profile_revision || "unknown"],
        ["Metric definition", shot.metric_definition_revision || 0],
        ["Quality flags", shot.quality_flags || 0],
        ["Scale quality flags", Number.isFinite(shot.scale_quality_flags) ?
          "0x" + shot.scale_quality_flags.toString(16) : "unavailable"]]) {
        const term = document.createElement("dt"), description = document.createElement("dd");
        term.textContent = label; description.textContent = String(value);
        list.append(term, description);
      }
      byId("shot-technical-details").hidden = false;
    }

    function renderStoredShot(shot, samples, scaleEvents = {items: [], eof: true},
                             pressureEvents = {items: [], eof: true}) {
      const graphMask = graphSettings.state().mask;
      byId("stored-shot-body").hidden = false;
      const items = samples?.items || [];
      const plotOrigin = shot.requested_monotonic_us || shot.start_monotonic_us;
      const pumpStart = (shot.start_monotonic_us - plotOrigin) / 1e6;
      const duration = Number.isFinite(shot.start_monotonic_us) && Number.isFinite(shot.end_monotonic_us) ?
        Math.max(0, (shot.end_monotonic_us - shot.start_monotonic_us) / 1e6) : null;
      const plotDuration = Number.isFinite(duration) ? duration + pumpStart : null;
      const bloomStart = Number.isFinite(shot.bloom_start_us) &&
        shot.bloom_start_us >= shot.start_monotonic_us ?
          (shot.bloom_start_us - plotOrigin) / 1e6 : null;
      const bloomEnd = Number.isFinite(shot.bloom_end_us) &&
        shot.bloom_end_us >= shot.bloom_start_us ?
          (shot.bloom_end_us - plotOrigin) / 1e6 : null;
      const bloomInterval = Number.isFinite(bloomStart) &&
        Number.isFinite(bloomEnd) && bloomEnd > bloomStart ?
          {start: bloomStart, end: bloomEnd} : null;
      const preinfusionFailures = {
        pressure_unavailable: "Pressure unavailable",
        pressure_timeout: "Pressure target not reached within 30 seconds",
        stop_request_failed: "Shot stop request failed",
        control_owner_conflict: "Pump or valve control is already owned",
      };
      const preinfusionFailure = preinfusionFailures[
        shot.preinfusion_failure_reason] || null;
      setIfChanged(byId("shot-preinfusion-status"), "textContent",
        preinfusionFailure ? "Preinfusion stopped: " + preinfusionFailure :
          bloomInterval ? "Bloom " + bloomStart.toFixed(1) + " s–" +
            bloomEnd.toFixed(1) + " s" : "");
      byId("shot-duration").textContent = Number.isFinite(duration) ? duration.toFixed(1) + " s" : "In progress";
      const onsetUs = Number.isFinite(shot.cup_onset_us) ? shot.cup_onset_us : null;
      const hasCupDuration = Number.isFinite(shot.cup_duration_us);
      const hasTailEnd = Number.isFinite(shot.scale_tail_end_us);
      const cupEndUs = hasTailEnd ? shot.scale_tail_end_us : shot.end_monotonic_us;
      const cupDuration = hasCupDuration ? shot.cup_duration_us / 1e6 :
        Number.isFinite(onsetUs) && Number.isFinite(cupEndUs) && cupEndUs >= onsetUs ?
          (cupEndUs - onsetUs) / 1e6 : null;
      byId("shot-cup-duration").textContent = Number.isFinite(cupDuration) ?
        cupDuration.toFixed(1) + " s" : "—";
      const cupEndpoint = !hasCupDuration && Number.isFinite(cupDuration) ?
        (hasTailEnd ? " · to end of drip capture" : " · to machine stop") : "";
      byId("shot-cup-onset").textContent = Number.isFinite(onsetUs) ?
        "Onset at " + secondsText(onsetUs - shot.start_monotonic_us) + cupEndpoint : "No cup onset recorded";
      const hasFinalYield = Number.isFinite(shot.final_yield_cg);
      const yieldCg = hasFinalYield ? shot.final_yield_cg : shot.last_weight_delta_cg;
      byId("shot-yield-label").textContent = hasFinalYield ? "Final yield" :
        Number.isFinite(yieldCg) ? "Last recorded yield" : "Yield";
      byId("shot-final-yield").textContent = Number.isFinite(yieldCg) ?
        (yieldCg / 100).toFixed(2) + " g" : "—";
      const tailNames = ["none", "no scale stream", "tail open", "stable", "timed out",
        "new brew", "machine recording ended", "reboot", "storage loss"];
      const tailReason = Number.isInteger(shot.scale_tail_reason) ?
        tailNames[shot.scale_tail_reason] || "unknown" :
        shot.scale_tail_reason === "machine_interrupted" ? tailNames[6] : shot.scale_tail_reason;
      byId("shot-tail-status").textContent = tailReason ?
        String(tailReason).replaceAll("_", " ") : "—";
      const temperatures = items.map(item => item.temperature_mean_c).filter(Number.isFinite);
      const range = temperatures.reduce((value, temperature) =>
        [Math.min(value[0], temperature), Math.max(value[1], temperature)], [Infinity, -Infinity]);
      byId("shot-temperature-range").textContent = temperatures.length ?
        range[0].toFixed(1) + "–" + range[1].toFixed(1) + " °C" : "—";
      const rows = {temperature: [], heater: [], pump: []};
      let previousEnd = null;
      for (const sample of samples?.thermal_samples || []) {
        if (sample.at_us < plotOrigin || sample.at_us >= shot.start_monotonic_us) continue;
        const time = (sample.at_us - plotOrigin) / 1e6;
        const temperature = Number.isFinite(sample.sensor_temperature_milli_c) &&
          Number.isFinite(sample.display_offset_milli_c) ?
            (sample.sensor_temperature_milli_c -
              sample.display_offset_milli_c) / 1000 : null;
        const heater = Number.isFinite(sample.heater_request_permille) ?
          sample.heater_request_permille : sample.heater_actual_permille;
        rows.temperature.push([time, temperature]);
        rows.heater.push([time, Number.isFinite(heater) ? heater / 10 : null]);
        previousEnd = time;
      }
      for (const item of items) {
        const start = (item.interval_start_us - plotOrigin) / 1e6;
        const end = (item.interval_end_us - plotOrigin) / 1e6;
        if (!Number.isFinite(start) || !Number.isFinite(end) || end < start) continue;
        if (previousEnd !== null && start > previousEnd + .001) {
          const gap = (previousEnd + start) / 2;
          rows.temperature.push([gap, null]); rows.heater.push([gap, null]);
          rows.pump.push([gap, null]);
        }
        rows.temperature.push([start, item.temperature_mean_c], [end, item.temperature_mean_c]);
        rows.heater.push([start, item.heat_percent], [end, item.heat_percent]);
        const pumpPercent = Number.isInteger(item.pump_strength_percent) &&
          item.pump_strength_percent >= 0 && item.pump_strength_percent <= 100 ?
            item.pump_strength_percent : null;
        rows.pump.push([end, pumpPercent]);
        previousEnd = end;
      }
      const tailOpen = shot.scale_tail_reason === "open" ||
        shot.scale_tail_reason === 2;
      let observedTailEndUs = null;
      const observeTailTimestamp = atUs => {
        if (!Number.isFinite(atUs) || !Number.isFinite(shot.end_monotonic_us) ||
            atUs <= shot.end_monotonic_us) return;
        observedTailEndUs = observedTailEndUs === null ? atUs :
          Math.max(observedTailEndUs, atUs);
      };
      if (tailOpen) {
        for (const event of scaleEvents?.items || []) {
          observeTailTimestamp(event.received_us);
          if (event.kind === "quality")
            observeTailTimestamp(event.loss_last_received_us);
        }
        for (const event of pressureEvents?.items || []) {
          observeTailTimestamp(event.received_us);
          if (event.kind === "quality")
            observeTailTimestamp(event.loss_last_received_us);
        }
      }
      const finishingEndUs = Number.isFinite(shot.scale_tail_end_us) ?
        shot.scale_tail_end_us : tailOpen ? observedTailEndUs : null;
      const tailEnd = Number.isFinite(finishingEndUs) ?
        Math.max(0, (finishingEndUs - plotOrigin) / 1e6) : null;
      const hasFinishing = Number.isFinite(plotDuration) &&
        Number.isFinite(tailEnd) && tailEnd > plotDuration;
      const graphEnd = hasFinishing ? tailEnd : plotDuration;
      if (hasFinishing) {
        for (const sample of samples?.thermal_samples || []) {
          if (!Number.isFinite(sample.at_us) || sample.at_us < shot.end_monotonic_us ||
              sample.at_us > finishingEndUs) continue;
          const time = (sample.at_us - plotOrigin) / 1e6;
          const temperature = Number.isFinite(sample.sensor_temperature_milli_c) &&
            Number.isFinite(sample.display_offset_milli_c) ?
              (sample.sensor_temperature_milli_c -
                sample.display_offset_milli_c) / 1000 : null;
          const heater = Number.isFinite(sample.heater_request_permille) ?
            sample.heater_request_permille : sample.heater_actual_permille;
          rows.temperature.push([time, temperature]);
          rows.heater.push([time, Number.isFinite(heater) ? heater / 10 : null]);
        }
      }
      const pressureItems = Array.isArray(pressureEvents?.items) ?
        pressureEvents.items : [];
      const pressureRows = [], pressureReasons = [];
      let lastPressureGeneration = null, pressureSamples = 0;
      for (const event of pressureItems) {
        if (!Number.isFinite(event.received_us)) continue;
        const time = (event.received_us - plotOrigin) / 1e6;
        if (!Number.isFinite(time) || time < 0 ||
            Number.isFinite(graphEnd) && time > graphEnd) continue;
        if (Number.isInteger(event.generation)) {
          if (lastPressureGeneration !== null &&
              event.generation !== lastPressureGeneration)
            pressureRows.push([time, null]);
          lastPressureGeneration = event.generation;
        }
        const flags = Number.isInteger(event.quality_flags) ?
          event.quality_flags : 0;
        const isSample = event.kind === "sample";
        const pressure = Number.isInteger(event.filtered_pressure_millibar) ?
          event.filtered_pressure_millibar / 1000 : null;
        if (!isSample || flags !== 0 || event.pressure_valid !== true ||
            event.has_filtered_pressure !== true || !Number.isFinite(pressure) ||
            pressure < 0 || pressure > 16) {
          pressureRows.push([time, null]);
          if (event.reason && !pressureReasons.includes(event.reason))
            pressureReasons.push(event.reason);
          const last = Number.isFinite(event.loss_last_received_us) ?
            (event.loss_last_received_us - plotOrigin) / 1e6 : time;
          const clippedLast = Number.isFinite(graphEnd) ? Math.min(last, graphEnd) : last;
          if (clippedLast > time) pressureRows.push([clippedLast, null]);
          continue;
        }
        pressureRows.push([time, pressure]);
        ++pressureSamples;
      }
      const events = Array.isArray(scaleEvents?.items) ? scaleEvents.items : [];
      const weightRows = [], flowRows = [], reasons = [];
      let lastScaleTime = null, gapPending = false, lastEventTime = 0;
      const addGap = time => {
        if (!Number.isFinite(time) || time < 0) return;
        weightRows.push([time, null]); flowRows.push([time, null]);
      };
      for (const event of events) {
        if (!Number.isFinite(event.received_us)) continue;
        const time = (event.received_us - plotOrigin) / 1e6;
        if (!Number.isFinite(time) || time < 0 ||
            Number.isFinite(graphEnd) && time > graphEnd) continue;
        lastEventTime = Math.max(lastEventTime, time);
        if (event.kind === "quality") {
          if (event.reason && !reasons.includes(event.reason)) reasons.push(event.reason);
          const first = Number.isFinite(event.loss_first_received_us) ?
            (event.loss_first_received_us - plotOrigin) / 1e6 : time;
          const last = Number.isFinite(event.loss_last_received_us) ?
            (event.loss_last_received_us - plotOrigin) / 1e6 : first;
          const clippedLast = Number.isFinite(graphEnd) ? Math.min(last, graphEnd) : last;
          if (lastScaleTime !== null && first > lastScaleTime) {
            addGap(Math.max(first, lastScaleTime + .000001));
          } else gapPending = true;
          if (clippedLast > first) addGap(clippedLast);
          gapPending = true;
          continue;
        }
        if (event.kind !== "sample" || !Number.isFinite(event.weight_cg) ||
            !Number.isFinite(event.reported_flow_cg_s)) continue;
        if ((event.quality_flags || 0) !== 0) {
          if (event.quality_flags && !reasons.includes("sample_quality")) reasons.push("sample_quality");
          if (lastScaleTime !== null && time > lastScaleTime) addGap((lastScaleTime + time) / 2);
          else if (time > 0) addGap(Math.max(0, time - .000001));
        } else if (gapPending && lastScaleTime !== null && time > lastScaleTime) {
          addGap((lastScaleTime + time) / 2);
        }
        const weight = event.weight_cg / 100;
        const flow = event.reported_flow_cg_s / 100;
        weightRows.push([time, weight]); flowRows.push([time, flow]);
        lastScaleTime = time;
        gapPending = false;
      }
      const xMax = Math.max(1, (duration || 0) + pumpStart, previousEnd || 0,
        Number.isFinite(tailEnd) ? tailEnd : 0, lastEventTime);
      const flowValues = flowRows.map(row => row[1]).filter(Number.isFinite);
      const commonOptions = {
        xMin: 0, xMax, alignTimeAxes: true, pumpStart,
        phases: recordedPhases(shot, {pumpStart,
          brewStart: shot.recipe?.preinfusion_enabled ?
            Number.isFinite(shot.normal_brew_start_us) ?
              (shot.normal_brew_start_us - plotOrigin) / 1e6 : null : pumpStart,
          end: graphEnd, finishingStart: hasFinishing ? plotDuration : null,
          preinfusion: shot.recipe?.preinfusion_enabled,
          preheat: Number.isFinite(shot.requested_monotonic_us)}),
        timeLabel: seconds => seconds.toFixed(1) + " s",
        readoutOnHover: true,
        ...(graphMask & 0x08 ? {tertiary: {rows: flowRows,
          color: "#54768b", label: "Reported flow", spanGaps: false,
          min: flowValues.reduce((min, value) => Math.min(min, value), 0),
          max: flowValues.reduce((max, value) => Math.max(max, value), 2.5)}} : {}),
        ...(graphMask & 0x04 ? {secondaryOverlays: [{rows: rows.pump,
          color: "#8b6fb1", label: "Pump request"}]} : {}),
      };
      inspect(shot, commonOptions.phases, xMax, [
        ["Pressure", pressureRows, "bar", "#157ab4", graphMask & 16],
        ["Pump request", rows.pump, "%", "#815bb0", graphMask & 4, true],
        ["Cup weight", weightRows, "g", "#148879", true],
        ["Reported flow", flowRows, "g/s", "#54768b", graphMask & 8],
        ["Temperature", rows.temperature, "°C", "#527c6c", graphMask & 1, true],
        ["Heater request", rows.heater, "%", "#956536", graphMask & 2, true],
      ]);
      drawSeries(byId("stored-shot-chart"), graphMask & 0x01 ? rows.temperature : [],
        null, "#527c6c", {
        ...commonOptions, unit: "°C", stepped: true,
        label: "Temperature, heat request, pump request and flow",
        readout: byId("stored-shot-chart-value"),
        phaseReadout: byId("stored-shot-phases"),
        ...(graphMask & 0x02 ? {secondary: {rows: rows.heater,
          color: "#956536", label: "Heat request"}} : {}),
      });
      drawSeries(byId("stored-scale-chart"), weightRows, null, "#527c6c", {
        ...commonOptions, unit: "g", precision: 2,
        primaryLabel: "Weight", label: "Scale weight, flow, pump request and pressure",
        readout: byId("stored-scale-value"),
        phaseReadout: byId("stored-scale-phases"),
        ...(graphMask & 0x10 ? {pressure: {rows: pressureRows,
          color: "#c14a90", label: "Pressure"}} : {}),
      });
      for (const [id, mask] of [["stored-shot-chart", 0x0f], ["stored-scale-chart", 0x1c]]) {
        const names = GRAPH_SERIES.filter(item => graphMask & mask & item.bit)
          .map(item => item.key === "heat" ? "heat request" :
            item.key === "pump" ? "pump request" : item.key);
        if (id === "stored-scale-chart") names.unshift("scale weight");
        setAttributeIfChanged(byId(id), "aria-label", names.length ?
          "Stored shot graph of " + names.join(", ") : "No stored graph lines selected");
      }
      for (const [prefix, mask] of [["stored-shot-", 0x0f], ["stored-scale-", 0x1c]]) {
        for (const item of GRAPH_SERIES.filter(item => mask & item.bit)) {
          setIfChanged(byId(prefix + item.key + "-legend"), "hidden", !(graphMask & item.bit));
        }
      }
      const baseline = Number.isFinite(shot.scale_baseline_weight_cg) ?
        (shot.scale_baseline_weight_cg / 100).toFixed(2) + " g baseline" :
        "baseline unavailable";
      const onset = Number.isFinite(onsetUs) ?
        "cup onset at " + secondsText(onsetUs - shot.start_monotonic_us) : "cup onset unavailable";
      byId("shot-scale-summary").textContent = baseline + " · " + onset;
      const eventWarning = scaleEvents?.incompleteReason ?
        "Scale trace incomplete: " + scaleEvents.incompleteReason :
        "";
      byId("shot-scale-events-status").textContent = events.length ?
        events.length + " scale event(s)" + (reasons.length ? " · gaps/quality: " + reasons.join(", ") : "") +
          (scaleEvents?.eof ? " · all recorded events loaded" : " · more recorded events not loaded") +
          (scaleEvents?.incompleteReason ? " · incomplete: " + scaleEvents.incompleteReason : "") +
          (shotScaleCaptureOpen(shot) ? " · scale tail is still open; refresh for updates" : "") :
        eventWarning || (Number.isFinite(shot.scale_baseline_weight_cg) ?
          "No scale notifications were recorded." : "No scale series was recorded for this shot.");
      const pressureWarning = pressureEvents?.incompleteReason ?
        "Pressure trace incomplete: " + pressureEvents.incompleteReason : "";
      byId("shot-pressure-summary").textContent = pressureItems.length ?
        pressureSamples + " valid pressure sample(s) · 0–16 bar measured" +
          (pressureReasons.length ? " · gaps/faults: " + pressureReasons.join(", ") : "") +
          (pressureEvents?.eof ? " · all recorded events loaded" :
            " · more recorded events not loaded") +
          (pressureEvents?.incompleteReason ?
            " · incomplete: " + pressureEvents.incompleteReason : "") :
        pressureWarning || "No pressure samples were recorded for this shot.";
      const warning = shot.quality_flags || items.some(item => item.quality_flags) ?
        " · recording contains flagged readings" : "";
      const fullRecording = samples?.eof && scaleEvents?.eof && pressureEvents?.eof &&
        !samples?.incompleteReason && !scaleEvents?.incompleteReason &&
        !pressureEvents?.incompleteReason;
      const recordingStatus = fullRecording ? "Full shot loaded" :
        !samples?.eof ? "Incomplete shot: " +
          (samples?.incompleteReason || "machine samples are incomplete") :
          "Machine or sensor trace incomplete: " +
            (samples?.incompleteReason || scaleEvents?.incompleteReason ||
             pressureEvents?.incompleteReason || "recording response is incomplete");
      byId("shot-samples-status").textContent = recordingStatus +
        " · " + items.length + " samples" + warning;
      const notice = byId("shot-notice");
      notice.textContent = !fullRecording ? recordingStatus :
        (warning || reasons.length || pressureReasons.length) ?
          "Some readings are missing or unreliable. See recording details." :
        shotScaleCaptureOpen(shot) ? "Still recording drips. Refresh to update." : "";
      notice.hidden = !notice.textContent;
      byId("load-more-samples").hidden = samples?.eof || !samples?.incompleteReason;
      byId("share-shot").hidden = false;
    }

  return {renderRecordingDetails, renderStoredShot};
}
