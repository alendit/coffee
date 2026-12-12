import {captureModeDisplay} from "./shot-profile.js";
import {drawSeries} from "./chart-rendering.js";
import {chartColors} from "./config.js";

export function createLogState() {
  return {downloading: false, analysisFile: null, analysisOffset: 0, logFiles: []};
}

export function createLogAnalysis(dependencies) {
  const {TextDecoder, Uint8Array, analysisWorker, api, atob, browserWorkspace, byId, delay, document, logState, refreshLogs, waitForJob, workspaceState} = dependencies;
    async function requestLogPage(filename, offset, length) {
      const request = await api("/v1/logs/range", {method: "POST",
        body: JSON.stringify({filename, offset, length})});
      const job = await waitForJob(request.value.job_id);
      if (job.state === "failed") throw new Error(job.error || "Log range failed.");
      if (!job.length && !job.eof) throw new Error("Log range did not advance.");
      return job;
    }

    async function readLogTail(filename) {
      await refreshLogs();
      const file = logState.logFiles.find(item => item.name === filename);
      if (!file) throw new Error("The active capture file is unavailable.");
      let offset = Math.max(0, Number(file.size_bytes || 0) - 16384);
      let text = "";
      let eof = false;
      while (!eof) {
        const job = await requestLogPage(filename, offset, 4096);
        const binary = atob(job.data_base64 || "");
        text += new TextDecoder("utf-8").decode(
          Uint8Array.from(binary, character => character.charCodeAt(0)));
        offset = job.next_offset;
        eof = Boolean(job.eof);
      }
      return text;
    }

    async function analyzeLog(filename, incremental, automatic) {
      if (document.hidden || byId("monitor-view").hidden) {
        workspaceState.pendingAutomaticAnalysis = filename;
        byId("log-progress").textContent = "Capture analysis paused while Monitor is inactive.";
        return null;
      }
      if (logState.downloading) {
        if (automatic) workspaceState.pendingAutomaticAnalysis = filename;
        return null;
      }
      if (!filename) return;
      logState.downloading = true;
      byId("download-log").disabled = true;
      byId("log-progress").textContent = "Preparing analysis worker…";
      try {
        const config = await api("/v1/config");
        const continuing = incremental && logState.analysisFile === filename;
        if (!continuing) {
          await analysisWorker.request({type: "reset", filename,
            target_temperature_c: config.value.target_temperature_c});
          logState.analysisFile = filename;
          logState.analysisOffset = 0;
        }
        let offset = logState.analysisOffset;
        let eof = false;
        while (!eof) {
          if (document.hidden || byId("monitor-view").hidden) {
            workspaceState.pendingAutomaticAnalysis = filename;
            byId("log-progress").textContent = "Capture analysis paused while Monitor is inactive.";
            return null;
          }
          byId("log-progress").textContent = filename + " · " +
            (offset / 1024).toFixed(0) + " KiB";
          const job = await requestLogPage(filename, offset, 4096);
          await analysisWorker.request({type: "page", data_base64: job.data_base64});
          offset = job.next_offset;
          logState.analysisOffset = offset;
          eof = Boolean(job.eof);
          if (!eof) await delay(100);
        }
        const result = await analysisWorker.request({type: "finish"});
        workspaceState.analysis = result.summary;
        if (automatic && workspaceState.analysis.shots.length) {
          workspaceState.selectedShot = workspaceState.analysis.shots.length - 1;
        }
        browserWorkspace.publish().catch(() => {});
        renderAnalysis(workspaceState.analysis);
        byId("log-progress").textContent = filename + " · " +
          (automatic ? "shot analysis complete" : "analysis complete");
        byId("run-analysis").disabled = false;
        return workspaceState.analysis;
      } catch (error) {
        byId("log-progress").textContent = error.message;
      } finally {
        logState.downloading = false;
        byId("download-log").disabled = false;
        const pending = workspaceState.pendingAutomaticAnalysis;
        if (pending && !document.hidden && !byId("monitor-view").hidden) {
          workspaceState.pendingAutomaticAnalysis = null;
          analyzeLog(pending, true, true).catch(error => {
            byId("log-progress").textContent = error.message;
          });
        }
      }
    }

    async function downloadLog() {
      return analyzeLog(byId("log-file").value, false, false);
    }

    function renderAnalysis(summary) {
      byId("record-count").textContent = summary.records;
      byId("frame-count").textContent = (summary.valid_frames.gicar || 0) + " / " +
        (summary.valid_frames.lcc || 0);
      byId("gap-count").textContent = summary.capture_gaps;
      byId("generated-count").textContent = summary.generated_records;
      const captureMode = captureModeDisplay(summary);
      byId("log-mode-source").textContent = "Capture mode · " + captureMode.label;
      byId("log-mode-source").title = captureMode.title;
      drawSeries(byId("log-temperature-chart"),
        summary.temperature_series.map(point => [point[0], point[1]]),
        Number.isFinite(summary.effective_target_temperature_c) ?
          summary.effective_target_temperature_c : summary.target_temperature_c, chartColors.temperature);
      drawSeries(byId("log-heater-chart"), summary.heater_series, null, chartColors.heater,
        {yMin: 0, yMax: 100, unit: "%", stepped: true});
      drawSeries(byId("log-applied-heater-chart"),
        summary.applied_heater_series || [], null, chartColors.heater,
        {yMin: 0, yMax: 100, unit: "%", primaryLabel: "Applied heat", stepped: true});
      const list = byId("shot-list"); list.replaceChildren();
      for (const [index, shot] of summary.shots.entries()) {
        const button = document.createElement("button");
        button.type = "button"; button.className = "shot-button";
        button.setAttribute("aria-pressed", String(index === workspaceState.selectedShot));
        button.textContent = "Shot " + (index + 1) + " · " + shot.duration_s.toFixed(1) + " s";
        button.addEventListener("click", () => {
          workspaceState.selectedShot = index; renderSelectedShot();
          browserWorkspace.selectUserShot(index).catch(() => {});
        });
        list.appendChild(button);
      }
      byId("shot-status").textContent = summary.shots.length ?
        summary.shots.length + " complete shot(s)" : "No complete shot detected";
      renderSelectedShot();
      browserWorkspace.publish().catch(() => {});
      const events = byId("capture-events"); events.replaceChildren();
      for (const item of summary.signal_events.slice(-80)) {
        const line = document.createElement("li");
        line.textContent = Number(item.time_s).toFixed(2) + " s · " +
          item.source + " · " + item.type + " · " + item.detail;
        events.appendChild(line);
      }
    }

    function renderSelectedShot() {
      const shot = workspaceState.analysis && workspaceState.analysis.shots[workspaceState.selectedShot];
      const detail = byId("shot-detail");
      if (!shot) { detail.textContent = "No selected shot."; return; }
      detail.textContent = [
        "Start " + shot.start_s.toFixed(1) + " s",
        "duration " + shot.duration_s.toFixed(1) + " s",
        shot.start_temperature_c.toFixed(1) + " °C start",
        shot.minimum_c === null ? "minimum unavailable" : shot.minimum_c.toFixed(1) + " °C minimum",
        shot.drop_c === null ? "drop unavailable" : shot.drop_c.toFixed(1) + " °C drop",
        shot.recovery_s === null ? "recovery not observed" : shot.recovery_s.toFixed(1) + " s recovery",
        shot.heater_during_percent === null ? "heater unavailable" :
          Math.round(shot.heater_during_percent) + "% heater demand during shot",
      ].join(" · ");
    }

  return {requestLogPage, readLogTail, analyzeLog, downloadLog, renderAnalysis, renderSelectedShot};
}
