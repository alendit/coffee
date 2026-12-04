import {APP_SOURCE_REFS} from "coffee:app-source-refs";
import {boot} from "./app-source/dashboard.js";
import {createAnalysisWorker, createBrowserWorkspace, createWorkspaceState} from "./app-source/worker-workspace.js";
import {createControllerState, createMonitoringState} from "./app-source/controller-state.js";
import {liveTemperatureProfile, captureModeDisplay, cleaningFlushLabel, shotPhases, phaseLabel} from "./app-source/shot-profile.js";
import {drawSeries} from "./app-source/chart-rendering.js";
import {createShotShareFile, decodeTaskTrace} from "./app-source/shot-sharing-trace.js";
import {createGraphSettingsClient} from "./app-source/graph-settings-client.js";
import {createDisplayRotationClient} from "./app-source/display-rotation-client.js";
import {createDirectControlClient, createOutputStopClient, createTargetFlowClient, DIRECT_SIGNALS} from "./app-source/control-clients.js";
import {drawExtractionWindows, drawChartIntervals, drawPumpStart} from "./app-source/chart-overlays.js";
import {expandColumnRecording} from "./app-source/recording-expansion.js";
import {ANALYSIS_KEY, DEFAULT_ANALYSIS, COMMAND_ACTIONS, PUMP_STRENGTH_DEBOUNCE_MS, GRAPH_SERIES, BREW_SETTING_FIELDS, storedScaleClientId, mergeBrewTemperatureConfig, buildBrewTemperatureRequest, prepareBrewTemperatureRequest, latestGicarFrameFromCapture, buildSemanticCommand} from "./app-source/config.js";

if (typeof window !== "undefined" && window.document) {
  window.addEventListener("DOMContentLoaded", () => {
    boot(window.document, window.fetch.bind(window), window.Worker,
      window.localStorage, null, window, APP_SOURCE_REFS);
  }, {once: true});
}

export {APP_SOURCE_REFS, boot, createAnalysisWorker, createBrowserWorkspace,
  createWorkspaceState, createControllerState, createMonitoringState,
  liveTemperatureProfile, captureModeDisplay, cleaningFlushLabel, shotPhases,
  phaseLabel, drawSeries, createShotShareFile, decodeTaskTrace,
  createGraphSettingsClient, createDisplayRotationClient,
  createDirectControlClient, createOutputStopClient, createTargetFlowClient,
  DIRECT_SIGNALS, drawExtractionWindows, drawChartIntervals, drawPumpStart,
  expandColumnRecording, ANALYSIS_KEY, DEFAULT_ANALYSIS, COMMAND_ACTIONS,
  PUMP_STRENGTH_DEBOUNCE_MS, GRAPH_SERIES, BREW_SETTING_FIELDS,
  storedScaleClientId, mergeBrewTemperatureConfig,
  buildBrewTemperatureRequest, prepareBrewTemperatureRequest,
  latestGicarFrameFromCapture, buildSemanticCommand};
export {berlinMidnightUtcUs, createShotStatistics, groupStatistics,
  normalizeStatisticsShot, statisticsPeriodRange, summarizeStatistics}
  from "./app-source/shot-statistics.js";
export {createConnectionOperations}
  from "./app-source/connection-operations.js";
