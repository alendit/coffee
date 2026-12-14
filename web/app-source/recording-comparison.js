import {drawSeries} from "./chart-rendering.js";
import {chartColors} from "./config.js";
import {expandColumnRecording} from "./recording-expansion.js";

export function createRecordingComparison(dependencies) {
  const {byId, cacheShotPressureEvents, cacheShotSamples, cacheShotScaleEvents, maxShotPressureEvents, maxShotSamples, maxShotScaleEvents, renderRecordingDetails, renderStoredShot, runShotOperation, setShotLoading, shotLabel, history, shotScaleCaptureOpen, shotState} = dependencies;
    const shotRecordingLoads = new Map();

    async function loadStoredRecording(id) {
      const state = shotState.shotHistory;
      const cached = state.samplesById.get(id);
      const cachedScaleEvents = state.scaleEventsById.get(id);
      const cachedPressureEvents = state.pressureEventsById.get(id);
      const cachedShot = state.detailById.get(id);
      if (cached?.eof && cachedScaleEvents?.eof &&
          cachedPressureEvents?.eof && cachedShot) {
        return {shot: cachedShot, samples: cached,
          scaleEvents: cachedScaleEvents, pressureEvents: cachedPressureEvents};
      }
      const pending = shotRecordingLoads.get(id);
      if (pending && pending.wanted()) return pending.load;
      const wanted = history.recordingWanted(id);
      const load = (async () => {
        const response = await runShotOperation("history", [id], wanted);
        if (!wanted()) throw new Error("Shot selection changed.");
        const recording = expandColumnRecording(response);
        const page = recording?.samples, scalePage = recording?.scale_events;
        const pressurePage = recording?.pressure_events ||
          {offset: 0, next_offset: 0, eof: true, items: []};
        const shot = recording?.shot;
        if (String(shot?.id) !== id || !page || !scalePage ||
            page.offset !== 0 || !Array.isArray(page.items) ||
            page.items.length > maxShotSamples || page.next_offset !== page.items.length ||
            typeof page.eof !== "boolean" ||
            scalePage.offset !== 0 || !Array.isArray(scalePage.items) ||
            scalePage.items.length > maxShotScaleEvents ||
            scalePage.next_offset !== scalePage.items.length ||
            typeof scalePage.eof !== "boolean" ||
            pressurePage.offset !== 0 || !Array.isArray(pressurePage.items) ||
            pressurePage.items.length > maxShotPressureEvents ||
            pressurePage.next_offset !== pressurePage.items.length ||
            typeof pressurePage.eof !== "boolean" ||
            (!page.eof && page.items.length === 0 && !recording.error) ||
            (!scalePage.eof && scalePage.items.length === 0 && !recording.error) ||
            (!pressurePage.eof && pressurePage.items.length === 0 && !recording.error)) {
          throw new Error("Controller returned an invalid recording.");
        }
        const thermal = recording.thermal_samples;
        const thermalFailure = thermal && (thermal.error || thermal.eof === false);
        const samples = {items: page.items, nextOffset: page.next_offset, eof: page.eof && !thermalFailure,
          thermal_samples: page.thermal_samples,
          incompleteReason: recording.error &&
            (!recording.error.section || recording.error.section === "samples") ?
              recording.error.message : thermalFailure ? thermal.error?.message ||
                "Thermal trace was incomplete" : page.eof ? null : "Recording response was incomplete"};
        const scaleEvents = {items: scalePage.items, nextOffset: scalePage.next_offset,
          eof: scalePage.eof, incompleteReason: recording.error &&
            (!recording.error.section || recording.error.section === "scale_events") ?
              recording.error.message : scalePage.eof ? null :
                "Recording response was incomplete"};
        const pressureEvents = {items: pressurePage.items,
          nextOffset: pressurePage.next_offset, eof: pressurePage.eof,
          incompleteReason: recording.error &&
            (!recording.error.section || recording.error.section === "pressure_events") ?
              recording.error.message : pressurePage.eof ? null :
                "Recording response was incomplete"};
        if (recording.view === "history") {
          if (Array.isArray(recording.stage_definitions))
            shot.stage_definitions = recording.stage_definitions;
        } else if (shot.recipe?.profile_kind === "stages") {
          // Controllers predating the history projection ignore the view flag.
          const pinned = await dependencies.recipeDetail(shot.recipe_id, shot.recipe_revision)
            .catch(() => null);
          if (!wanted()) throw new Error("Shot selection changed.");
          if (pinned?.id === shot.recipe_id && pinned.revision === shot.recipe_revision)
            shot.stage_definitions = pinned.profile?.definition?.stages;
        }
        state.detailById.set(id, shot);
        if (!shotScaleCaptureOpen(shot) && samples.eof && scaleEvents.eof &&
            pressureEvents.eof && !recording.error) {
          cacheShotSamples(id, samples);
          cacheShotScaleEvents(id, scaleEvents);
          cacheShotPressureEvents(id, pressureEvents);
        } else {
          state.samplesById.delete(id);
          state.scaleEventsById.delete(id);
          state.pressureEventsById.delete(id);
        }
        return {shot, samples, scaleEvents, pressureEvents};
      })();
      shotRecordingLoads.set(id, {load, wanted});
      try { return await load; }
      finally { if (shotRecordingLoads.get(id)?.load === load) shotRecordingLoads.delete(id); }
    }

    function drawShotComparison(first, firstSamples, second, secondSamples) {
      const comparison = byId("shot-comparison");
      if (!first || !second || !firstSamples || !secondSamples) { comparison.hidden = true; return; }
      comparison.hidden = false;
      byId("shot-comparison-charts").hidden = false;
      const sampleSummary = samples => samples.items.length + " sample(s)" +
        (samples.eof ? " · complete" : " · incomplete (" +
          (samples.incompleteReason || "more samples are available") + ")");
      byId("comparison-metadata").textContent = shotLabel(first) + " (solid) · " +
        sampleSummary(firstSamples) + " | " + shotLabel(second) + " (dashed) · " +
        sampleSummary(secondSamples) + " · traces start at each shot's 0 s";
      const seriesFor = (shot, samples) => {
        const origin = shot.start_monotonic_us;
        const rows = [];
        let previousEnd = null;
        for (const sample of samples) {
          const start = (sample.interval_start_us - origin) / 1e6;
          const end = (sample.interval_end_us - origin) / 1e6;
          if (!Number.isFinite(start) || !Number.isFinite(end) || end < start) continue;
          if (previousEnd !== null && start > previousEnd + .001) {
            rows.push({time: previousEnd + .000001, temperature: null, heater: null});
          }
          for (const time of [start, end]) rows.push({time,
            temperature: sample.temperature_mean_c, heater: sample.heat_percent});
          previousEnd = end;
        }
        return rows;
      };
      const a = seriesFor(first, firstSamples.items), b = seriesFor(second, secondSamples.items);
      const combined = a.concat(b);
      const xMax = combined.reduce((value, row) => Math.max(value, row.time), 1);
      const comparisonBloom = [
        [first, "rgba(84, 118, 139, 0.15)"],
        [second, "rgba(131, 114, 149, 0.15)"],
      ].map(([shot, color]) => {
        const start = Number.isFinite(shot.bloom_start_us) &&
          Number.isFinite(shot.start_monotonic_us) ?
            (shot.bloom_start_us - shot.start_monotonic_us) / 1e6 : null;
        const end = Number.isFinite(shot.bloom_end_us) &&
          Number.isFinite(shot.start_monotonic_us) ?
            (shot.bloom_end_us - shot.start_monotonic_us) / 1e6 : null;
        return Number.isFinite(start) && Number.isFinite(end) && end > start ?
          {start, end, color} : null;
      }).filter(Boolean);
      const timeLabel = value => value.toFixed(0) + " s";
      const temperatures = combined.map(row => row.temperature).filter(Number.isFinite);
      const minTemp = temperatures.length ? temperatures.reduce((a, b) => Math.min(a, b), Infinity) : 0;
      const maxTemp = temperatures.length ? temperatures.reduce((a, b) => Math.max(a, b), -Infinity) : 1;
      const tempPad = Math.max(.5, (maxTemp - minTemp) * .08);
      const temperatureChart = byId("shot-temperature-comparison");
      const heaterChart = byId("shot-heater-comparison");
      const comparisonStyle = {label: "Comparison", stroke: "#837295", dash: [6, 4], stepped: true};
      drawSeries(temperatureChart, a.map(row => [row.time, row.temperature]),
        null, chartColors.temperature, {xMin: 0, xMax, yMin: minTemp - tempPad,
          yMax: maxTemp + tempPad, unit: "°C", timeLabel, label: "Temperature",
          bloomInterval: comparisonBloom,
          stepped: true, overlays: [{...comparisonStyle, rows: b.map(row => [row.time, row.temperature])}]});
      drawSeries(heaterChart, a.map(row => [row.time, row.heater]),
        null, chartColors.heater, {xMin: 0, xMax, yMin: 0, yMax: 100, unit: "%", timeLabel,
          label: "Requested heater percentage", stepped: true,
          bloomInterval: comparisonBloom,
          overlays: [{...comparisonStyle, rows: b.map(row => [row.time, row.heater])}]});
      temperatureChart.comparisonState = {first: a, second: b, xMax};
      heaterChart.comparisonState = {first: a, second: b, xMax};
      temperatureChart.dataset.comparisonReady = String(a.length + b.length > 0);
      heaterChart.dataset.comparisonReady = String(a.length + b.length > 0);
    }

    async function refreshShotComparison(loadedPrimary = null) {
      const state = shotState.shotHistory;
      const current = history.beginComparisonRead();
      const first = state.items.find(item => String(item.id) === state.selectedId);
      const second = state.items.find(item => String(item.id) === state.compareId);
      if (!state.comparisonEnabled || !first || !second || first.id === second.id) {
        byId("shot-comparison").hidden = true;
        return;
      }
      byId("shot-comparison").hidden = false;
      byId("shot-comparison-charts").hidden = true;
      byId("comparison-metadata").dataset.loading = "true";
      byId("comparison-metadata").textContent = "Loading complete comparison traces…";
      try {
        const [left, right] = await Promise.all([
          loadedPrimary || loadStoredRecording(String(first.id)),
          loadStoredRecording(String(second.id)),
        ]);
        if (!current()) return;
        drawShotComparison(left.shot, left.samples, right.shot, right.samples);
        const primary = state.samplesById.get(state.selectedId);
        if (primary) {
          renderStoredShot(state.detailById.get(state.selectedId) || first, primary,
            state.scaleEventsById.get(state.selectedId),
            state.pressureEventsById.get(state.selectedId));
        }
      } catch (error) {
        if (current()) {
          byId("comparison-metadata").textContent = "Comparison load failed: " + error.message;
          byId("shot-comparison").hidden = false;
        }
      } finally {
        if (current()) byId("comparison-metadata").dataset.loading = "false";
      }
    }

    async function showStoredShot() {
      const state = shotState.shotHistory;
      const shotId = state.selectedId;
      const current = history.beginSelectionRead(shotId);
      byId("shot-share-status").hidden = true;
      if (!shotId) return;
      byId("refresh-selected-shot").hidden = false;
      const summary = state.items.find(shot => String(shot.id) === shotId);
      byId("stored-shot-detail").textContent = Number.isFinite(summary?.start_utc_us) ?
        new Date(summary.start_utc_us / 1000).toLocaleString() : "Selected shot";
      byId("shot-comparison").hidden = true;
      byId("shot-technical-details").hidden = true;
      byId("shot-technical-details").open = false;
      const existing = state.samplesById.get(shotId);
      const existingEvents = state.scaleEventsById.get(shotId);
      const existingPressureEvents = state.pressureEventsById.get(shotId);
      const cached = existing?.eof && existingEvents?.eof &&
        existingPressureEvents?.eof && state.detailById.has(shotId);
      setShotLoading(!cached);
      if (!cached) {
        byId("stored-shot-body").hidden = true;
        byId("shot-samples-status").textContent = "";
        byId("load-more-samples").hidden = true;
      }
      try {
        const recording = await loadStoredRecording(shotId);
        if (!current()) return;
        const {shot: detail, samples, scaleEvents, pressureEvents} = recording;
        const started = Number.isFinite(detail.start_utc_us) ? new Date(detail.start_utc_us / 1000).toLocaleString() : shotLabel(detail);
        const recipe = detail.recipe?.name;
        byId("stored-shot-detail").textContent = recipe && recipe !== "Unspecified" ? recipe + " · " + started : started;
        renderRecordingDetails(detail);
        setShotLoading(false);
        renderStoredShot(detail, samples, scaleEvents, pressureEvents);
        await refreshShotComparison(recording);
      } catch (error) {
        if (current()) {
          byId("stored-shot-detail").textContent = "Shot detail load failed: " + error.message;
          byId("shot-scale-events-status").textContent = error.message;
          byId("load-more-samples").hidden = false;
        }
      } finally {
        if (current()) {
          setShotLoading(false);
          dependencies.loadReview(shotId);
        }
      }
    }

  return {refreshShotComparison, showStoredShot};
}
