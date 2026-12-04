import {GRAPH_SERIES} from "./config.js";

export function createGraphSettingsView(dependencies) {
  const {byId, controller, graphSettings, renderStoredShot, renderTaskView, setAttributeIfChanged, setIfChanged, shotState, taskState} = dependencies;
    function renderGraphSettings() {
      const current = graphSettings.state();
      const snapshot = current.snapshot || {};
      for (const [prefix, statusId] of [
        ["graph-", "graph-series-status"],
        ["stored-graph-", "stored-graph-series-status"]]) {
        for (const series of GRAPH_SERIES) {
          const input = byId(prefix + series.key);
          setIfChanged(input, "checked", (current.mask & series.bit) !== 0);
          setIfChanged(input, "disabled", !controller.connected || !current.available);
        }
        const status = byId(statusId);
        const text = current.message || (snapshot.state === "corrupt" ||
          snapshot.state === "unavailable" ?
            "Using all graph lines · " + (snapshot.error || snapshot.state) + "." :
            "Saved graph choice loaded.");
        setIfChanged(status, "textContent", text);
        setIfChanged(status, "hidden", current.available && !current.failed &&
          !current.busy && !current.pending && !current.dirty &&
          !["corrupt", "unavailable", "unknown"].includes(snapshot.state));
        setAttributeIfChanged(status, "title", snapshot.error || "");
      }
    }

    function refreshStoredShotGraph() {
      const state = shotState.shotHistory;
      if (!state || !state.selectedId) return;
      const shot = state.detailById.get(state.selectedId);
      const samples = state.samplesById.get(state.selectedId);
      if (!shot || !samples) return;
      renderStoredShot(shot, samples,
        state.scaleEventsById.get(state.selectedId) || {items: [], eof: true},
        state.pressureEventsById.get(state.selectedId) || {items: [], eof: true});
    }

    function setGraphSeries(bit, checked) {
      const current = graphSettings.state();
      const mask = checked ? current.mask | bit : current.mask & ~bit;
      const write = graphSettings.setMask(mask);
      renderGraphSettings();
      renderTaskView(taskState.taskView);
      refreshStoredShotGraph();
      return Promise.resolve(write).finally(() => {
        renderGraphSettings();
        renderTaskView(taskState.taskView);
        refreshStoredShotGraph();
      });
    }

    function bindGraphSeriesControls(prefix) {
      for (const series of GRAPH_SERIES) {
        byId(prefix + series.key).addEventListener("change", event =>
          setGraphSeries(series.bit, event.target.checked));
      }
    }
    bindGraphSeriesControls("graph-");
    bindGraphSeriesControls("stored-graph-");

  return {renderGraphSettings, refreshStoredShotGraph, setGraphSeries, bindGraphSeriesControls};
}
