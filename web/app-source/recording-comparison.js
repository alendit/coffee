import {drawSeries} from "./chart-rendering.js";
import {expandColumnRecording} from "./recording-expansion.js";

export function createRecordingComparison(dependencies) {
  const {byId, cacheShotPressureEvents, cacheShotSamples, cacheShotScaleEvents, maxShotPressureEvents, maxShotSamples, maxShotScaleEvents, renderRecordingDetails, renderStoredShot, runShotOperation, setShotLoading, shotLabel, shotRecordingLoads, shotScaleCaptureOpen, shotState} = dependencies;
    function shotSamplesWanted(id) {
      const state = shotState.shotHistory;
      return !byId("shots-view").hidden && (id === state.selectedId ||
        state.comparisonEnabled && id === state.compareId);
    }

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
      if (shotRecordingLoads.has(id)) return shotRecordingLoads.get(id);
      const load = (async () => {
        const wanted = () => shotSamplesWanted(id);
        const response = await runShotOperation("recording", [id], wanted);
        const recording = expandColumnRecording(response);
        if (!wanted()) throw new Error("Shot selection changed.");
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
        const samples = {items: page.items, nextOffset: page.next_offset, eof: page.eof,
          thermal_samples: page.thermal_samples,
          incompleteReason: recording.error &&
            (!recording.error.section || recording.error.section === "samples") ?
              recording.error.message : page.eof ? null : "Recording response was incomplete"};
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
      shotRecordingLoads.set(id, load);
      try { return await load; }
      finally { if (shotRecordingLoads.get(id) === load) shotRecordingLoads.delete(id); }
    }

    function drawShotComparison(first, firstSamples, second, secondSamples) {
      const comparison = byId("shot-comparison");
      if (!first || !second || !firstSamples || !secondSamples) { comparison.hidden = true; return; }
      comparison.hidden = false;
      byId("shot-comparison-charts").hidden = false;
      const sampleSummary = samples => samples.items.length + " sample(s)" +
        (samples.eof ? " · complete" : " · incomplete (" +
          (samples.incompleteReason || "more samples are available") + ")");
      byId("comparison-metadata").textContent = shotLabel(first) + " (blue) · " +
        sampleSummary(firstSamples) + " | " + shotLabel(second) + " (lavender) · " +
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
            rows.push({time: (previousEnd + start) / 2, temperature: null, heater: null});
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
      drawSeries(byId("shot-temperature-comparison"), a.map(row => [row.time, row.temperature]),
        null, "#54768b", {xMin: 0, xMax, yMin: minTemp - tempPad,
          yMax: maxTemp + tempPad, unit: "°C", timeLabel, label: "Temperature",
          bloomInterval: comparisonBloom,
          stepped: true, overlays: [{label: "Comparison", stroke: "#837295", dash: [6, 4],
            stepped: true, rows: b.map(row => [row.time, row.temperature])}]});
      drawSeries(byId("shot-heater-comparison"), a.map(row => [row.time, row.heater]),
        null, "#54768b", {xMin: 0, xMax, yMin: 0, yMax: 100, unit: "%", timeLabel,
          label: "Requested heater percentage", stepped: true,
          bloomInterval: comparisonBloom,
          overlays: [{label: "Comparison", stroke: "#837295", dash: [6, 4],
            stepped: true, rows: b.map(row => [row.time, row.heater])}]});
      temperatureChart.comparisonState = {first: a, second: b, xMax};
      heaterChart.comparisonState = {first: a, second: b, xMax};
      temperatureChart.dataset.comparisonReady = String(a.length + b.length > 0);
      heaterChart.dataset.comparisonReady = String(a.length + b.length > 0);
    }

    async function refreshShotComparison(loadedPrimary = null) {
      const state = shotState.shotHistory;
      const sequence = ++state.comparisonSequence;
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
        const loadAllSamples = async shot => {
          const id = String(shot.id);
          if (sequence !== state.comparisonSequence) return null;
          if (loadedPrimary && id === state.selectedId) return loadedPrimary;
          const recording = await loadStoredRecording(id);
          if (sequence !== state.comparisonSequence) return null;
          return recording;
        };
        const loaded = await Promise.all([loadAllSamples(first), loadAllSamples(second)]);
        if (sequence !== state.comparisonSequence || loaded.some(item => !item)) return;
        drawShotComparison(loaded[0].shot, loaded[0].samples, loaded[1].shot, loaded[1].samples);
        const primary = state.samplesById.get(state.selectedId);
        if (primary) {
          renderStoredShot(state.detailById.get(state.selectedId) || first, primary,
            state.scaleEventsById.get(state.selectedId),
            state.pressureEventsById.get(state.selectedId));
        }
      } catch (error) {
        if (sequence === state.comparisonSequence) {
          byId("comparison-metadata").textContent = "Comparison load failed: " + error.message;
          byId("shot-comparison").hidden = false;
        }
      } finally {
        if (sequence === state.comparisonSequence) byId("comparison-metadata").dataset.loading = "false";
      }
    }

    async function showStoredShot() {
      const state = shotState.shotHistory;
      const shotId = state.selectedId;
      const sequence = ++state.selectionSequence;
      ++state.comparisonSequence;
      byId("shot-share-status").hidden = true;
      if (!shotId) return;
      byId("refresh-selected-shot").hidden = false;
      const current = () => sequence === state.selectionSequence && shotId === state.selectedId &&
        !byId("shots-view").hidden;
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
      if (cached) renderStoredShot(state.detailById.get(shotId), existing,
        existingEvents, existingPressureEvents);
      else {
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
        if (current()) setShotLoading(false);
      }
    }

  return {shotSamplesWanted, loadStoredRecording, drawShotComparison, refreshShotComparison, showStoredShot};
}
