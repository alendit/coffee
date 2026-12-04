import {APP_SOURCE_REFS} from "coffee:app-source-refs";
import {ANALYSIS_KEY, DEFAULT_ANALYSIS, COMMAND_ACTIONS,
  storedScaleClientId, latestGicarFrameFromCapture, buildSemanticCommand} from "./config.js";
import {createAnalysisWorker, createBrowserWorkspace,
  createWorkspaceState} from "./worker-workspace.js";
import {createControllerState, createMonitoringState} from "./controller-state.js";
import {liveTemperatureProfile, cleaningFlushLabel} from "./shot-profile.js";
import {createShotShareFile} from "./shot-sharing-trace.js";
import {createGraphSettingsClient} from "./graph-settings-client.js";
import {createDisplayRotationClient} from "./display-rotation-client.js";
import {createDirectControlClient, createOutputStopClient,
  createTargetFlowClient, DIRECT_SIGNALS} from "./control-clients.js";
import {createControlRenderers} from "./control-renderers.js";
import {createTaskState, createTaskView} from "./task-view.js";
import {createRecipePumpUi} from "./recipe-pump-ui.js";
import {createRecipeLibrary} from "./recipe-library.js";
import {createPowerState, createPumpOperations} from "./pump-operations.js";
import {createGraphSettingsView} from "./graph-settings-view.js";
import {createNavigationState, createRecipeWakeView} from "./recipe-wake-view.js";
import {createScaleState, createScaleApi} from "./scale-api.js";
import {createPumpInterfaceState, createTransportSettingsView} from "./transport-settings-view.js";
import {createDisplayRotationState, createDisplayRotationView} from "./display-rotation-view.js";
import {createBrewSettingsView} from "./brew-settings-view.js";
import {createConnectionOperations} from "./connection-operations.js";
import {createShotState, createShotHistory} from "./shot-history.js";
import {createFlowModelFit} from "./flow-model-fit.js";
import {createShotReview} from "./shot-review.js";
import {createShotStatistics} from "./shot-statistics.js";
import {createRecordingDetails} from "./recording-details.js";
import {createRecordingComparison} from "./recording-comparison.js";
import {createLogState, createLogAnalysis} from "./log-analysis.js";
import {createBrowserRouter} from "./browser-router.js";
  export function boot(document, fetchImpl, WorkerClass, storage, clock = null, root = globalThis, sourceRefs = APP_SOURCE_REFS) {
    const byId = id => document.getElementById(id);
    const localStore = storage || root.localStorage;
    const monotonicNow = clock && typeof clock.monotonicNow === "function" ?
      clock.monotonicNow : () => root.performance &&
        typeof root.performance.now === "function" ? root.performance.now() : Date.now();
    const fetcher = fetchImpl || root.fetch.bind(root);
    const analysisWorker = createAnalysisWorker(WorkerClass || root.Worker);
    const controller = createControllerState();
    const taskState = createTaskState();
    const powerState = createPowerState();
    const shotState = createShotState();
    const workspaceState = createWorkspaceState();
    const logState = createLogState();
    const scaleState = createScaleState(storedScaleClientId(localStore));
    const pumpInterfaceState = createPumpInterfaceState();
    const displayRotationState = createDisplayRotationState();
    const monitoringState = createMonitoringState();
    const navigationState = createNavigationState();
    let router;
    let brewSettingsView;
    let renderSelectedShot = () => {};
    const {
      api, setStatus, secondsText, renderLiveShotSummary, renderScaleStatus,
      submitScaleAction,
    } = createScaleApi({byId, controller,
        document, fetcher, monotonicNow, pollState, root, scaleState});
    const browserWorkspace = createBrowserWorkspace(analysisWorker, controller, workspaceState, document, sourceRefs, () => renderSelectedShot());
    root.workspace = browserWorkspace;
    byId("analysis-source").value = localStore.getItem(ANALYSIS_KEY) || DEFAULT_ANALYSIS;
    const graphSettings = createGraphSettingsClient(api, () => Date.now());
    const displayRotation = createDisplayRotationClient(api, () => Date.now());
    const direct = createDirectControlClient(api,
      "browser-" + Date.now().toString(36) + "-" + Math.random().toString(36).slice(2, 10));
    const outputStop = createOutputStopClient(api, scaleState.scaleClientId,
      () => Date.now());
    const targetFlow = createTargetFlowClient(api, scaleState.scaleClientId,
      () => Date.now());
    const directRows = new Map();
    for (const signal of DIRECT_SIGNALS) {
      const row = document.createElement("div"); row.className = "control-row";
      const label = document.createElement("label");
      label.htmlFor = "control-" + signal.name; label.textContent = signal.label;
      const select = document.createElement("select");
      select.id = label.htmlFor; select.disabled = true;
      for (const [value, text] of [["auto", "Auto"], ["on", signal.group === "inputs" ? "Pressed" : "On"],
          ["off", signal.group === "inputs" ? "Released" : "Off"]]) {
        const option = document.createElement("option"); option.value = value; option.textContent = text;
        select.appendChild(option);
      }
      const status = document.createElement("small");
      row.append(label, select, status); byId("control-" + signal.group).appendChild(row);
      directRows.set(signal.name, {select, status});
      select.addEventListener("change", () => applyDirect("set", signal.name, select.value));
    }

    const controlView = createControlRenderers({
      byId, controller, direct, directRows, document, outputStop, targetFlow,
      taskState,
    });
    let taskView, recordingDetails, recordingComparison, connectionOperations, recipeLibrary;
    const recipePumpUi = createRecipePumpUi({
      api, browserWorkspace, byId,
      clearTimeout: root.clearTimeout.bind(root), controller, pollState,
      renderTaskView: (...args) => taskView.renderTaskView(...args),
      setAttributeIfChanged: controlView.setAttributeIfChanged,
      setIfChanged: controlView.setIfChanged,
      setTimeout: root.setTimeout.bind(root), taskState,
    });
    const pumpOperations = createPumpOperations({
      api, browserWorkspace, byId, controller, pollState, powerState,
      pumpState: recipePumpUi.pumpState,
      renderTaskView: (...args) => taskView.renderTaskView(...args),
      setIfChanged: controlView.setIfChanged, taskState,
    });
    brewSettingsView = createBrewSettingsView({
      api, byId, controller, document,
      setAttributeIfChanged: controlView.setAttributeIfChanged,
    });
    const transportSettingsView = createTransportSettingsView({
      api, byId, controller, pumpInterfaceState,
      setIfChanged: controlView.setIfChanged,
    });
    const displayRotationView = createDisplayRotationView({
      byId, controller, displayRotation, displayRotationState,
      setIfChanged: controlView.setIfChanged,
    });
    const graphSettingsView = createGraphSettingsView({
      byId, controller, graphSettings,
      renderStoredShot: (...args) => recordingDetails.renderStoredShot(...args),
      renderTaskView: (...args) => taskView.renderTaskView(...args),
      setAttributeIfChanged: controlView.setAttributeIfChanged,
      setIfChanged: controlView.setIfChanged, shotState, taskState,
    });
    taskView = createTaskView({
      byId, controller, graphSettings, monotonicNow, powerState,
      pumpState: recipePumpUi.pumpState,
      renderGraphSettings: graphSettingsView.renderGraphSettings,
      renderOutputStop: controlView.renderOutputStop,
      renderPumpStrength: recipePumpUi.renderPumpStrength,
      observeRecipeTask: task => recipeLibrary?.observeTask(task),
      renderTargetFlow: controlView.renderTargetFlow,
      sendTaskAction: pumpOperations.sendTaskAction,
      setAttributeIfChanged: controlView.setAttributeIfChanged,
      setIfChanged: controlView.setIfChanged, taskState,
    });
    connectionOperations = createConnectionOperations({
      api, byId, controller, document,
      loadMachinePower: pumpOperations.loadMachinePower,
      loadWakeStatus: pumpOperations.loadWakeStatus,
      logState, monotonicNow, pollState, renderState,
      setInterval: root.setInterval.bind(root), setStatus,
      setTimeout: root.setTimeout.bind(root),
    });
    const shotReview = createShotReview({api, byId, document,
      readReview: (id, wanted) => connectionOperations.runShotOperation("review", [id], wanted)});
    const shotHistoryView = createShotHistory({
      byId, controller, document, monotonicNow,
      onSelection: () => router?.sync(),
      selectReview: shotReview.select,
      runShotOperation: connectionOperations.runShotOperation,
      shotPageSize: connectionOperations.shotPageSize, shotState,
      showStoredShot: (...args) => recordingComparison.showStoredShot(...args),
    });
    const shotStatisticsView = createShotStatistics({
      byId, controller, document,
      runShotOperation: connectionOperations.runShotOperation,
      shotState, now: () => Date.now(),
      setTimeout: root.setTimeout.bind(root),
      clearTimeout: root.clearTimeout.bind(root),
    });
    const flowModelFit = createFlowModelFit({api, byId, controller, document, targetFlow,
      runShotOperation: connectionOperations.runShotOperation, shotPageSize: connectionOperations.shotPageSize});
    recordingDetails = createRecordingDetails({
      byId, document, graphSettings, secondsText,
      setAttributeIfChanged: controlView.setAttributeIfChanged,
      setIfChanged: controlView.setIfChanged,
      shotScaleCaptureOpen: shotHistoryView.shotScaleCaptureOpen,
    });
    recordingComparison = createRecordingComparison({
      byId,
      cacheShotPressureEvents: shotHistoryView.cacheShotPressureEvents,
      cacheShotSamples: shotHistoryView.cacheShotSamples,
      cacheShotScaleEvents: shotHistoryView.cacheShotScaleEvents,
      maxShotPressureEvents: connectionOperations.maxShotPressureEvents,
      maxShotSamples: connectionOperations.maxShotSamples,
      maxShotScaleEvents: connectionOperations.maxShotScaleEvents,
      renderRecordingDetails: recordingDetails.renderRecordingDetails,
      renderStoredShot: recordingDetails.renderStoredShot,
      runShotOperation: connectionOperations.runShotOperation,
      setShotLoading: shotHistoryView.setShotLoading,
      shotLabel: shotHistoryView.shotLabel,
      shotRecordingLoads: connectionOperations.shotRecordingLoads,
      shotScaleCaptureOpen: shotHistoryView.shotScaleCaptureOpen, shotState,
    });
    const logAnalysis = createLogAnalysis({
      TextDecoder: root.TextDecoder, Uint8Array: root.Uint8Array,
      analysisWorker, api, atob: root.atob.bind(root), browserWorkspace, byId,
      delay: connectionOperations.delay, document, logState,
      refreshLogs: connectionOperations.refreshLogs,
      waitForJob: connectionOperations.waitForJob, workspaceState,
    });
    recipeLibrary = createRecipeLibrary({api, byId, controller, document,
      delay: connectionOperations.delay, sendTaskAction: pumpOperations.sendTaskAction});
    const recipeWakeView = createRecipeWakeView({
      analyzeLog: logAnalysis.analyzeLog, api, byId, controller, flowModelFit,
      direct, displayRotationState, document,
      onNavigation: () => router?.sync("push"),
      loadShotPage: shotHistoryView.loadShotPage, navigationState, openRecipeLibrary: recipeLibrary.enter,
      selectVisibleShot: shotHistoryView.selectVisibleShot,
      powerState, pumpInterfaceState,
      refreshBrewSettings: brewSettingsView.refreshBrewSettings,
      refreshDisplayRotation: displayRotationView.refreshDisplayRotation,
      refreshFlowDebugCapture: transportSettingsView.refreshFlowDebugCapture,
      refreshPumpInterface: transportSettingsView.refreshPumpInterface,
      refreshUartCapture: transportSettingsView.refreshUartCapture,
      renderBrewSettings: brewSettingsView.renderBrewSettings,
      renderDirect: controlView.renderDirect,
      renderDisplayRotation: displayRotationView.renderDisplayRotation,
      renderPumpInterface: transportSettingsView.renderPumpInterface,
      renderTargetFlow: controlView.renderTargetFlow,
      renderTaskView: taskView.renderTaskView,
      setBrewSettingsMessage: brewSettingsView.setMessage,
      shotState, shotStatisticsView,
      targetFlow, taskState, workspaceState,
    });

    const {
      renderDirect, renderOutputStop, targetFlowSettingsFromInputs,
      renderTargetFlow, outputStopSettingsFromInputs,
    } = controlView;
    const {
      sendTaskAction, loadWakeStatus, renderMachinePower, saveMachinePower,
      reportMachinePowerActivity, sendWake, renderHeaderIndicators,
    } = pumpOperations;
    const {renderGraphSettings, refreshStoredShotGraph} = graphSettingsView;
    const {renderTaskView} = taskView;
    const {saveWakeConfig, applyDirect, showView} = recipeWakeView;
    const {
      renderPumpInterface, refreshUartCapture, submitUartCapture,
      refreshFlowDebugCapture, submitFlowDebugCapture, refreshPumpInterface,
      submitPumpInterface,
    } = transportSettingsView;
    const {renderDisplayRotation, refreshDisplayRotation, submitDisplayRotation} = displayRotationView;
    const {
      renderBrewSettings, refreshBrewSettings, submitBrewSettings,
      reloadBrewSettingsDraft,
    } = brewSettingsView;
    const {
      connect, autoConnect, refreshLogs, shotPageSize, delay,
    } = connectionOperations;
    const {
      shotDateValue, parseShotDate, lastSevenShotDays, renderShotDateLabel,
      visibleShotItems, selectVisibleShot, renderShotPickers, loadShotPage,
    } = shotHistoryView;
    const {refreshShotComparison, showStoredShot} = recordingComparison;
    const {readLogTail, analyzeLog, downloadLog} = logAnalysis;
    renderSelectedShot = logAnalysis.renderSelectedShot;

    function showShotSubview(subview, load = true) {
      if (subview !== "history" && subview !== "statistics") return;
      const history = shotState.shotHistory;
      const sameSubview = history.subview === subview;
      const statistics = subview === "statistics";
      if (!sameSubview) {
        history.subview = subview;
        history.pageSequence++;
        history.paging = false;
        ++history.selectionSequence;
        ++history.comparisonSequence;
      }
      byId("shot-history-pane").hidden = statistics;
      byId("shot-statistics-pane").hidden = !statistics;
      byId("show-shot-history").setAttribute("aria-pressed",
        String(!statistics));
      byId("show-shot-statistics").setAttribute("aria-pressed",
        String(statistics));
      router?.sync("push");
      if (!statistics) shotStatisticsView.leave();
      if (!load) return;
      if (statistics) return shotStatisticsView.enter();
      if (!controller.connected) return;
      return history.loaded ? selectVisibleShot() : loadShotPage(true);
    }

    router = createBrowserRouter({root,
      currentRoute: () => ({view: navigationState.view,
        subview: shotState.shotHistory.subview, shotId: shotState.shotHistory.selectedId}),
      applyRoute: route => {
        if (route.view === "shots") {
          showShotSubview(route.subview, false);
          if (route.subview === "history") {
            const state = shotState.shotHistory;
            ++state.pageSequence; state.paging = false;
            ++state.selectionSequence; ++state.comparisonSequence;
            state.linkedId = state.selectedId = route.shotId;
            renderShotPickers();
          }
        }
        return showView(route.view).then(() => renderShotPickers());
      },
    });

    byId("show-monitor").addEventListener("click", () => showView(false));
    byId("show-recipes").addEventListener("click", () => showView("recipes"));
    byId("show-settings").addEventListener("click", () => showView("settings"));
    byId("show-shots").addEventListener("click", () => showView("shots"));
    byId("show-shot-history").addEventListener("click", () =>
      showShotSubview("history"));
    byId("show-shot-statistics").addEventListener("click", () =>
      showShotSubview("statistics"));
    byId("show-control").addEventListener("click", () => showView(true));
    byId("task-open-recipes").addEventListener("click", () => sendTaskAction("left"));
    byId("task-open-history").addEventListener("click", () => sendTaskAction("right"));
    byId("task-up-ready").addEventListener("click", () => sendTaskAction("up"));
    byId("task-down-ready").addEventListener("click", () => sendTaskAction("down"));
    byId("task-up-chart").addEventListener("click", () => sendTaskAction("up"));
    byId("task-down-chart").addEventListener("click", () => sendTaskAction("down"));
    byId("task-center-ready").addEventListener("click", () => sendTaskAction("center"));
    byId("task-center-chart").addEventListener("click", () => sendTaskAction("center"));
    byId("task-wake").addEventListener("click", () => sendWake());
    byId("task-temperature-override").addEventListener("change", event =>
      sendTaskAction("override", {enabled: event.target.checked}));
    byId("scale-output-stop-enabled").addEventListener("change", () => {
      const settings = outputStopSettingsFromInputs();
      const request = outputStop.apply(
        byId("scale-output-stop-enabled").checked,
        settings.runout_g, settings.delay_ms);
      renderOutputStop();
      request.then(renderOutputStop);
    });
    for (const id of ["scale-output-stop-runout", "scale-output-stop-delay"]) {
      byId(id).addEventListener("change", () => {
        const settings = outputStopSettingsFromInputs();
        const request = outputStop.apply(
          byId("scale-output-stop-enabled").checked,
          settings.runout_g, settings.delay_ms);
        renderOutputStop();
        request.then(renderOutputStop);
      });
    }
    const saveTargetFlowSettings = event => {
      const taskEnabled = event.target.id === "target-flow-task-enabled";
      const enabled = taskEnabled ?
        byId("target-flow-task-enabled").checked :
        byId("target-flow-enabled").checked;
      byId("target-flow-task-enabled").checked = enabled;
      byId("target-flow-enabled").checked = enabled;
      const settings = targetFlowSettingsFromInputs(enabled);
      if (!settings) {
        renderTargetFlow();
        return;
      }
      targetFlow.markDirty();
      const request = targetFlow.apply(settings);
      renderTargetFlow();
      request.then(renderTargetFlow);
    };
    for (const id of ["target-flow-task-enabled", "target-flow-enabled",
        "target-flow-delay",
        "target-flow-drive-exponent", "target-flow-pressure-coefficient",
        "target-flow-observation-noise",
        "target-flow-learning-window",
        "target-flow-max-pressure", "target-flow-handoff-pressure"]) {
      byId(id).addEventListener("change", saveTargetFlowSettings);
    }
    byId("target-flow-calibrate-flow").addEventListener("click", () => {
      targetFlow.startCalibration("flow").then(renderTargetFlow);
      renderTargetFlow();
    });
    byId("target-flow-calibrate-pressure").addEventListener("click", () => {
      targetFlow.startCalibration("pressure").then(renderTargetFlow);
      renderTargetFlow();
    });
    byId("wake-config-form").addEventListener("submit", saveWakeConfig);
    byId("machine-power-form").addEventListener("submit", saveMachinePower);
    byId("machine-power-form").addEventListener("input", () => {
      powerState.powerSettingsDirty = true;
      byId("machine-power-settings-status").textContent = "Unsaved power settings";
    });
    for (const eventName of ["click", "keydown", "input", "change"]) {
      document.addEventListener(eventName, reportMachinePowerActivity, true);
    }
    byId("task-auth-details").addEventListener("toggle", () => {
      if (byId("task-auth-details").open) loadWakeStatus();
    });
    byId("refresh-shots").addEventListener("click", () => loadShotPage(true));
    byId("refresh-health").addEventListener("click", () => refreshMonitoring());
    byId("scale-start").addEventListener("click", () => submitScaleAction("start"));
    byId("scale-scan").addEventListener("click", () => submitScaleAction("scan"));
    byId("scale-tare").addEventListener("click", () => submitScaleAction("tare"));
    byId("load-more-shots").addEventListener("click", () => loadShotPage(false));
    function setShotDateDraft(range) {
      byId("shots-date-from").value = range.from;
      byId("shots-date-to").value = range.to;
      shotState.calendarMonth = parseShotDate(range.to);
      shotState.calendarChoosingEnd = false;
      renderShotCalendar();
    }
    function renderShotCalendar() {
      const from = byId("shots-date-from").value, to = byId("shots-date-to").value;
      const year = shotState.calendarMonth.getFullYear(), month = shotState.calendarMonth.getMonth();
      byId("shots-calendar-month").textContent = shotState.calendarMonth.toLocaleDateString(undefined,
        {month: "long", year: "numeric"});
      const days = byId("shots-calendar-days");
      days.replaceChildren();
      const padding = (new Date(year, month, 1).getDay() + 6) % 7;
      for (let i = 0; i < padding; i++) days.appendChild(document.createElement("span"));
      const count = new Date(year, month + 1, 0).getDate();
      for (let day = 1; day <= count; day++) {
        const date = new Date(year, month, day), value = shotDateValue(date);
        const button = document.createElement("button");
        button.type = "button"; button.textContent = String(day);
        button.setAttribute("aria-label", date.toLocaleDateString(undefined,
          {weekday: "long", day: "numeric", month: "long", year: "numeric"}));
        button.setAttribute("aria-pressed", String(value === from || value === to));
        button.setAttribute("data-in-range", String(value > from && value < to));
        button.addEventListener("click", () => {
          if (!shotState.calendarChoosingEnd) {
            byId("shots-date-from").value = value;
            byId("shots-date-to").value = value;
          } else {
            byId("shots-date-from").value = value < from ? value : from;
            byId("shots-date-to").value = value < from ? from : value;
          }
          shotState.calendarChoosingEnd = !shotState.calendarChoosingEnd;
          renderShotCalendar();
        });
        days.appendChild(button);
      }
      byId("shots-date-error").hidden = true;
    }
    byId("shots-date-filter").addEventListener("toggle", () => {
      if (byId("shots-date-filter").open) setShotDateDraft(shotState.shotHistory.dateRange);
    });
    byId("shots-date-filter").addEventListener("keydown", event => {
      if (event.key === "Escape") byId("shots-date-filter").open = false;
    });
    for (const [id, delta] of [["shots-month-previous", -1], ["shots-month-next", 1]]) {
      byId(id).addEventListener("click", () => {
        shotState.calendarMonth = new Date(shotState.calendarMonth.getFullYear(), shotState.calendarMonth.getMonth() + delta, 1);
        renderShotCalendar();
      });
    }
    for (const id of ["shots-date-from", "shots-date-to"]) {
      byId(id).addEventListener("change", () => {
        const date = parseShotDate(byId(id).value);
        if (date) shotState.calendarMonth = date;
        shotState.calendarChoosingEnd = false;
        renderShotCalendar();
      });
    }
    byId("shots-last-seven-days").addEventListener("click", () => setShotDateDraft(lastSevenShotDays()));
    byId("apply-shots-dates").addEventListener("click", () => {
      const from = byId("shots-date-from").value, to = byId("shots-date-to").value;
      if (!parseShotDate(from) || !parseShotDate(to) || from > to) {
        const error = byId("shots-date-error");
        error.hidden = false;
        error.textContent = "Enter a valid date range.";
        return;
      }
      shotState.shotHistory.dateRange = {from, to};
      shotState.shotHistory.linkedId = "";
      byId("shots-date-filter").open = false;
      renderShotDateLabel();
      return loadShotPage(true);
    });
    setShotDateDraft(shotState.shotHistory.dateRange);
    renderShotDateLabel();
    byId("shots-valid-only").addEventListener("change", event => {
      const state = shotState.shotHistory;
      state.linkedId = "";
      state.validOnly = event.target.checked === true;
      ++state.selectionSequence; ++state.comparisonSequence;
      const selection = selectVisibleShot();
      if (!state.paging && !state.eof && visibleShotItems().length < shotPageSize) {
        return loadShotPage(false, shotPageSize);
      }
      return selection;
    });
    byId("shot-picker").addEventListener("change", event => {
      const state = shotState.shotHistory;
      state.selectedId = event.target.value;
      state.linkedId = "";
      router.sync("push");
      if (state.compareId === state.selectedId) {
        state.compareId = String(visibleShotItems().find(item => String(item.id) !== state.selectedId)?.id || "");
      }
      renderShotPickers();
      return showStoredShot();
    });
    byId("compare-shot-picker").addEventListener("change", event => {
      shotState.shotHistory.compareId = event.target.value;
      return refreshShotComparison();
    });
    byId("enable-shot-comparison").addEventListener("change", event => {
      const state = shotState.shotHistory;
      state.comparisonEnabled = event.target.checked === true;
      if (!state.comparisonEnabled) {
        ++state.comparisonSequence;
        byId("shot-comparison").hidden = true;
      } else if (state.compareId === state.selectedId) {
        state.compareId = String(visibleShotItems().find(item => String(item.id) !== state.selectedId)?.id || "");
      }
      renderShotPickers();
      if (state.comparisonEnabled) return refreshShotComparison();
    });
    byId("load-more-samples").addEventListener("click", async () => {
      await showStoredShot();
    });
    byId("refresh-selected-shot").addEventListener("click", async () => {
      const id = shotState.shotHistory.selectedId;
      if (!id) return;
      shotState.shotHistory.samplesById.delete(id);
      shotState.shotHistory.detailById.delete(id);
      shotState.shotHistory.scaleEventsById.delete(id);
      shotState.shotHistory.pressureEventsById.delete(id);
      await showStoredShot();
    });
    byId("share-shot").addEventListener("click", async () => {
      const status = byId("shot-share-status");
      status.hidden = true;
      try {
        const id = shotState.shotHistory.selectedId;
        const review = shotReview.savedForShare(id);
        const file = createShotShareFile(document, id, root, review);
        if (root.navigator.canShare?.({files: [file]})) {
          await root.navigator.share({files: [file]});
        } else {
          const url = root.URL.createObjectURL(file), link = document.createElement("a");
          link.href = url; link.download = file.name; link.click();
          root.setTimeout(() => root.URL.revokeObjectURL(url), 1000);
        }
      } catch (error) {
        if (error.name !== "AbortError") {
          status.textContent = "Couldn't share shot: " + error.message;
          status.hidden = false;
        }
      }
    });
    byId("control-refresh").addEventListener("click", async () => {
      await direct.refresh(); renderDirect();
    });
    byId("control-release").addEventListener("click", () => applyDirect("release"));
    byId("control-heat-percent").addEventListener("input", event => {
      byId("control-heat-value").textContent = event.target.value + "%";
    });
    byId("control-heat-form").addEventListener("submit", event => {
      event.preventDefault();
      applyDirect("set", "heater_request", Number(byId("control-heat-percent").value));
    });
    byId("control-heat-auto").addEventListener("click", () => applyDirect("set", "heater_request", "auto"));
    root.setInterval(() => {
      if (!navigationState.directVisible) return;
      renderDirect();
      if (!document.hidden && controller.connected && direct.needsRenewal()) applyDirect("renew");
    }, 500);
    function mergeGraphPayload(value) {
      const incoming = value && value.graphs;
      if (!incoming || !incoming.temperature || !incoming.flow) return value;
      const currentRuntime = String(value.runtime_id || "");
      if (controller.graphRuntimeId !== currentRuntime) {
        controller.graphs = null;
        controller.graphRuntimeId = currentRuntime;
      }
      const baseMs = Number(incoming.base_monotonic_us) / 1000;
      const safeBaseMs = Number.isFinite(baseMs) ? baseMs : 0;
      const prior = controller.graphs || {temperature: null, flow: null};
      const temperature = incoming.temperature;
      let temperaturePoints = temperature.full || !prior.temperature ||
          prior.temperature.epoch !== temperature.epoch ? [] :
        prior.temperature.points.slice();
      let nextSequence = temperature.full || !prior.temperature ||
          prior.temperature.epoch !== temperature.epoch ?
        Number(temperature.sequence) - (temperature.points || []).length + 1 :
        Number(prior.temperature.sequence) + 1;
      for (const point of temperature.points || []) {
        if (!Array.isArray(point) || point.length < 3) continue;
        const sequence = nextSequence++;
        temperaturePoints.push([safeBaseMs + Number(point[0]), point[1],
          point[2], sequence]);
      }
      temperaturePoints = temperaturePoints.slice(-60);
      const temperatureState = {
        epoch: temperature.epoch,
        sequence: Number(temperature.sequence) || 0,
        points: temperaturePoints,
      };

      const flow = incoming.flow;
      const resetFlow = flow.full || !prior.flow || prior.flow.epoch !== flow.epoch;
      let flowPoints = resetFlow ? [] : prior.flow.points.slice();
      for (const point of flow.points || []) {
        if (!Array.isArray(point) || point.length < 4) continue;
        const id = point[3];
        const row = [safeBaseMs + Number(point[0]), point[1], point[2], id];
        const existing = flowPoints.findIndex(item => item[3] === id);
        if (existing >= 0) flowPoints[existing] = row;
        else flowPoints.push(row);
      }
      flowPoints.sort((left, right) => left[0] - right[0]);
      flowPoints = flowPoints.filter(point => point[0] >= safeBaseMs - 60000)
        .slice(-60);
      const flowState = {
        epoch: flow.epoch,
        revision: Number(flow.revision) || 0,
        points: flowPoints,
      };
      controller.graphs = {temperature: temperatureState, flow: flowState};
      if (typeof incoming.cursor === "string") controller.graphCursor = incoming.cursor;
      const machineValue = {...(value.machine || {})};
      machineValue.temperature_graph_60s = temperaturePoints.map(point => point[1]);
      machineValue.heater_graph_60s = temperaturePoints.map(point => point[2]);
      machineValue.scale_flow_history_60s = flowPoints.map(point => [
        Math.round(point[0] * 1000), point[1], point[2]]);
      machineValue.scale_flow_revision = flowState.revision;
      value.machine = machineValue;
      return value;
    }

    function renderState(value, requestStartedAtMs = monotonicNow()) {
      value = mergeGraphPayload(value);
      if (value.network === undefined && controller.state && controller.state.network) {
        value = {...value, network: controller.state.network};
      }
      if (monitoringState.value) value.monitoring = monitoringState.value;
      controller.state = value;
      const history = shotState.shotHistory;
      if (history.storageRetryPending && !history.paging &&
          monotonicNow() >= history.storageRetryAtMs &&
          value.data_plane?.shot_store_state === "ready" &&
          !byId("shots-view").hidden) {
        history.storageRetryPending = false;
        loadShotPage(true).catch(() => {});
      }
      taskState.taskView = value.task_view || null;
      renderMachinePower(value.machine_power || null);
      const previousGraphMask = graphSettings.state().mask;
      let savedGraphSettings = value.brew_temperature &&
        value.brew_temperature.graph_settings;
      if (!savedGraphSettings && value.task_view) {
        savedGraphSettings = {runtime_id: value.runtime_id ||
            value.task_view.runtime_id, mask: value.task_view.graph_mask,
          revision: value.task_view.graph_mask_revision,
          state: value.task_view.graph_mask_state,
          error: value.task_view.graph_mask_error};
      }
      if (savedGraphSettings && typeof savedGraphSettings === "object") {
        graphSettings.observe({...savedGraphSettings,
          runtime_id: savedGraphSettings.runtime_id || value.runtime_id});
      }
      renderGraphSettings();
      renderDisplayRotation();
      if (graphSettings.state().mask !== previousGraphMask) {
        refreshStoredShotGraph();
      }
      controller.stateReceivedAtMs = Number.isFinite(requestStartedAtMs) ?
        requestStartedAtMs : monotonicNow();
      outputStop.observe(value.output_stop || {});
      targetFlow.observe(value.target_flow || {});
      renderScaleStatus(value.scale || {});
      renderLiveShotSummary(value.data_plane || {}, value.machine || {});
      const version = byId("firmware-version");
      if (version) version.textContent = value.firmware_version ? "· v" + value.firmware_version : "";
      browserWorkspace.publish().catch(() => {});
      const live = value.machine || {};
      const fresh = Number.isFinite(live.sample_age_ms) && live.sample_age_ms <= 5000;
      const cleaningMode = live.timer_state === "cleaning";
      byId("live-temperature").textContent = fresh && Number.isFinite(live.temperature_c) ?
        live.temperature_c.toFixed(1) + " °C" : "No fresh data";
      const temperatureProfile = liveTemperatureProfile(live);
      byId("steam-indicator").hidden =
        !temperatureProfile.steamActive || cleaningMode;
      byId("live-cleaning-indicator").hidden = !cleaningMode;
      byId("live-cleaning-flushes").textContent = cleaningFlushLabel(live);
      byId("mode-source").textContent =
        cleaningMode ? "Cleaning cycle" : temperatureProfile.modeSourceLabel;
      byId("mode-source").title = cleaningMode ?
        "The LCC owns pump and temperature control during cleaning." :
        temperatureProfile.modeSourceTitle;
      byId("temperature-age").textContent = fresh ?
        "Sample age " + live.sample_age_ms + " ms" : "Waiting for fresh machine data";
      byId("heater-percent").textContent = Number.isFinite(live.heater_percent) ?
        Math.round(live.heater_percent) + "%" : "—";
      byId("machine-timer").textContent = live.timer_text || "—";
      byId("machine-state").textContent = live.timer_state || "off";
      const transport = value.transport || {};
      byId("transport-state").textContent = transport.state || "unknown";
      byId("transport-detail").textContent = transport.generated_command_available ?
        "Machine controls ready" : "Machine signals forwarding";
      renderHeaderIndicators(value);
      renderTaskView(taskState.taskView);
      const health = value.data_plane || {};
      renderMonitoringStatus();
      const available = transport.generated_command_available === true;
      byId("command-submit").disabled = !available;
      scheduleCompletedShotAnalysis(live, health);
    }

    function timerSeconds(text) {
      const match = /^(\d+):(\d{2})$/.exec(String(text || ""));
      return match ? Number(match[1]) * 60 + Number(match[2]) : null;
    }

    function scheduleCompletedShotAnalysis(live, health) {
      const historyRevision = health.shot_history_revision;
      if (Number.isInteger(historyRevision) && historyRevision >= 0) {
        const previousRevision = controller.shotHistoryRevision;
        controller.shotHistoryRevision = historyRevision;
        if (previousRevision !== undefined &&
            previousRevision !== historyRevision) {
          shotStatisticsView.shotCompleted();
        }
      }
      const previous = controller.lastTimerState;
      controller.lastTimerState = live.timer_state || "off";
      if (previous !== "shot" || live.timer_state !== "last-shot") return;
      const duration = timerSeconds(live.timer_text);
      const filename = health.active_path;
      if (!Number.isFinite(duration) || duration < 7 || !filename) return;
      byId("log-progress").textContent = "Shot ended · waiting for the capture flush…";
      const refresh = () => analyzeLog(filename, true, true).catch(error => {
        byId("log-progress").textContent = error.message;
      });
      root.setTimeout(refresh, 1500);
      root.setTimeout(refresh, 65000);
    }

    function renderHealth(health, transport) {
      const grid = byId("health-grid");
      const rows = [
        ["Storage", health.storage_state || "starting"],
        ["Storage queue", (health.storage_queue_depth || 0) + " · high " + (health.storage_queue_high_water || 0)],
        ["Dropped records", health.storage_dropped_records || 0],
        ["Write / flush latency", (health.storage_write_last_us || 0) + " / " + (health.storage_flush_last_us || 0) + " µs"],
        ["Storage errors", health.storage_errors || 0],
        ["Display", (health.display_awake ? "awake" : "asleep") + " · " +
          (health.display_power_reason || "reason unavailable")],
        ["Display sleep / wake transitions", (health.display_sleep_transitions || 0) + " / " +
          (health.display_wake_transitions || 0)],
        ["Display manual wakes", health.display_manual_wakes || 0],
        ["Machine signal age at last display sleep", health.display_last_sleep_us ?
          health.display_last_sleep_uart_age_ms + " ms" : "no sleep recorded"],
        ["Display renders / skipped", (health.display_renders || 0) + " / " + (health.display_skipped || 0)],
        ["Display render / push", (health.display_render_last_us || 0) + " / " + (health.display_push_last_us || 0) + " µs"],
        ["Telemetry queue / drops", (health.telemetry_queue_depth || 0) + " / " + (health.telemetry_dropped_records || 0)],
        ["Forwarded bytes LCC / Gicar", (transport.rx_bytes_lcc_to_gicar || 0) + " / " + (transport.rx_bytes_gicar_to_lcc || 0)],
      ];
      grid.replaceChildren();
      for (const [label, value] of rows) {
        const term = document.createElement("dt"), detail = document.createElement("dd");
        term.textContent = label; detail.textContent = value; grid.append(term, detail);
      }
    }

    function renderMonitoringStatus() {
      const status = byId("health-status");
      const monitoring = monitoringState;
      if (monitoring.loading) {
        status.textContent = "Refreshing monitoring…";
      } else if (monitoring.error) {
        status.textContent = monitoring.updatedAt === null ?
          "Refresh failed: " + monitoring.error :
          "Refresh failed · showing stale data: " + monitoring.error;
      } else if (monitoring.updatedAt === null) {
        status.textContent = "Not loaded · refresh to inspect worker status.";
      } else if (!controller.connected) {
        status.textContent = "Monitoring is stale · controller disconnected.";
      } else if (monitoring.value && controller.state &&
                 monitoring.value.runtime_id !== controller.state.runtime_id) {
        status.textContent = "Monitoring is stale · controller runtime changed.";
      } else {
        const age = Math.max(0, monotonicNow() - monitoring.updatedAt);
        status.textContent = age > 15000 ?
          "Monitoring is stale · last refreshed " + Math.floor(age / 1000) + " s ago." :
          age < 1000 ? "Monitoring updated just now." :
            "Monitoring updated " + Math.floor(age / 1000) + " s ago.";
      }
    }

    async function refreshMonitoring() {
      const monitoring = monitoringState;
      if (monitoring.loading) return;
      const requestSequence = ++monitoring.requestSequence;
      monitoring.loading = true;
      monitoring.error = "";
      renderMonitoringStatus();
      try {
        const response = await api("/v1/health");
        if (requestSequence !== monitoring.requestSequence) return;
        monitoring.value = response.value;
        monitoring.updatedAt = monotonicNow();
        if (controller.state) {
          controller.state = {...controller.state, monitoring: response.value};
          browserWorkspace.publish().catch(() => {});
        }
        renderHealth(response.value.data_plane || {}, response.value.transport || {});
      } catch (error) {
        if (requestSequence === monitoring.requestSequence) {
          monitoring.error = error.message;
        }
      } finally {
        if (requestSequence === monitoring.requestSequence) {
          monitoring.loading = false;
          renderMonitoringStatus();
        }
      }
    }

    function statePath() {
      return controller.graphCursor ? "/v1/state?cursor=" +
        encodeURIComponent(controller.graphCursor) : "/v1/state";
    }

    async function pollState() {
      if (controller.state) renderScaleStatus(controller.state.scale || {});
      if (controller.polling || !controller.connection) return;
      controller.polling = true;
      const connectionSequence = controller.connectionSequence;
      const requestSequence = ++controller.stateRequestSequence;
      controller.pollingRequestId = requestSequence;
      const requestStartedAtMs = monotonicNow();
      try {
        const response = await api(statePath());
        if (connectionSequence !== controller.connectionSequence ||
            requestSequence !== controller.stateRequestSequence) return;
        controller.connected = true;
        setStatus("Connected", true);
        renderState(response.value, requestStartedAtMs);
        if (outputStop.needsReconcile()) {
          await outputStop.refresh();
          if (connectionSequence !== controller.connectionSequence ||
              requestSequence !== controller.stateRequestSequence) return;
          renderOutputStop();
        }
        if (targetFlow.needsReconcile() ||
            navigationState.settingsVisible && targetFlow.needsModelRefresh()) {
          await targetFlow.refresh();
          if (connectionSequence !== controller.connectionSequence ||
              requestSequence !== controller.stateRequestSequence) return;
          renderTargetFlow();
        }
        if (navigationState.settingsVisible) {
          try { await refreshBrewSettings(); }
          catch (error) {
            brewSettingsView.setRefreshError(error.message);
            renderBrewSettings();
          }
          try { await refreshDisplayRotation(); }
          catch (error) {
            displayRotationState.displayRotation.message = error.message;
            renderDisplayRotation();
          }
        }
      } catch (error) {
        if (connectionSequence !== controller.connectionSequence ||
            requestSequence !== controller.stateRequestSequence) return;
        controller.connected = false;
        controller.graphCursor = null;
        setStatus("Reconnecting · " + error.message, false);
        byId("command-submit").disabled = true;
        renderScaleStatus(controller.state && controller.state.scale);
        renderOutputStop();
        renderTargetFlow();
        renderLiveShotSummary({}, {}, true);
        renderBrewSettings();
        renderPumpInterface(pumpInterfaceState.pumpInterface.server);
        renderDisplayRotation();
        renderMonitoringStatus();
      } finally {
        if (controller.pollingRequestId === requestSequence) {
          controller.polling = false;
          controller.pollingRequestId = null;
        }
        if (connectionSequence === controller.connectionSequence && navigationState.directVisible) {
          await direct.refresh(); renderDirect();
        }
      }
    }

    byId("apply-agent-selection").addEventListener("click", () => {
      const applied = browserWorkspace.applyAgentSelection();
      if (applied && typeof applied.catch === "function") applied.catch(() => {});
    });
    byId("refresh-logs").addEventListener("click", async () => {
      try { await refreshLogs(); } catch (error) { byId("log-progress").textContent = error.message; }
    });
    byId("log-file").addEventListener("change", () => {
      byId("download-log").disabled = !byId("log-file").value || logState.downloading;
    });
    byId("download-log").addEventListener("click", downloadLog);
    byId("brew-settings-form").addEventListener("submit", submitBrewSettings);
    byId("brew-settings-retry").addEventListener("click", () => submitBrewSettings());
    byId("brew-settings-reload").addEventListener("click", reloadBrewSettingsDraft);
    byId("display-sleep-retry").addEventListener("click", () => submitBrewSettings());
    byId("display-sleep-reload").addEventListener("click", reloadBrewSettingsDraft);
    byId("pump-interface-mode").addEventListener("change", event => {
      pumpInterfaceState.pumpInterface.draft = event.target.value;
      pumpInterfaceState.pumpInterface.dirty = true;
      pumpInterfaceState.pumpInterface.message = "Unsaved transport selection.";
      renderPumpInterface(pumpInterfaceState.pumpInterface.server);
    });
    byId("pump-interface-form").addEventListener("submit", submitPumpInterface);
    byId("uart-capture-enabled").addEventListener("change", submitUartCapture);
    byId("flow-debug-capture-enabled").addEventListener("change", submitFlowDebugCapture);
    byId("display-rotation-select").addEventListener("change", event => {
      displayRotation.setRotation(Number(event.target.value));
      displayRotationState.displayRotation = {...displayRotationState.displayRotation,
        ...displayRotation.state(), server: displayRotation.state().snapshot};
      renderDisplayRotation();
    });
    byId("display-rotation-form").addEventListener("submit", submitDisplayRotation);
    byId("display-rotation-retry").addEventListener("click", async () => {
      await displayRotation.retry();
      displayRotationState.displayRotation = {...displayRotationState.displayRotation,
        ...displayRotation.state(), server: displayRotation.state().snapshot};
      renderDisplayRotation();
    });
    byId("display-rotation-reload").addEventListener("click", async () => {
      await displayRotation.reload();
      displayRotationState.displayRotation = {...displayRotationState.displayRotation,
        ...displayRotation.state(), server: displayRotation.state().snapshot};
      renderDisplayRotation();
    });
    byId("command-form").addEventListener("submit", async event => {
      event.preventDefault();
      try {
        const actionId = byId("command-action").value;
        const action = COMMAND_ACTIONS[actionId];
        if (!action) throw new Error("Choose a supported machine command.");
        byId("command-status").textContent = "Preparing " + action.label + "…";
        const active = controller.state && controller.state.data_plane &&
          controller.state.data_plane.active_path;
        if (!active) throw new Error("The active capture log is unavailable.");
        const tail = await readLogTail(active);
        const command = buildSemanticCommand(actionId, latestGicarFrameFromCapture(tail));
        const result = await api("/v1/commands", {method: "POST",
          body: JSON.stringify({direction: command.direction,
                                payload_hex: command.payload_hex})});
        const id = result.value.id;
        byId("command-status").textContent = command.label + " queued · " + id;
        for (let attempt = 0; attempt < 40; attempt++) {
          const receipt = await api("/v1/commands/" + id);
          if (["completed", "partial", "failed"].includes(receipt.value.state)) {
            byId("command-status").textContent = command.label + " · " +
              receipt.value.state + " · " + receipt.value.bytes_enqueued + " byte(s) queued";
            return;
          }
          await delay(100);
        }
        byId("command-status").textContent = "Command receipt is still pending.";
      } catch (error) { byId("command-status").textContent = error.message; }
    });
    byId("replace-analysis").addEventListener("click", async () => {
      const source = byId("analysis-source").value;
      try {
        await analysisWorker.request({type: "replace", source});
        localStore.setItem(ANALYSIS_KEY, source);
        byId("analysis-result").textContent = "Worker analysis replaced.";
        if (workspaceState.analysis) byId("run-analysis").disabled = false;
      } catch (error) { byId("analysis-result").textContent = error.message; }
    });
    byId("run-analysis").addEventListener("click", async () => {
      try {
        const result = await analysisWorker.request({type: "run"});
        workspaceState.customAnalysis = result.result;
        browserWorkspace.publish().catch(() => {});
        byId("analysis-result").textContent = JSON.stringify(result.result).slice(0, 1200);
      } catch (error) { byId("analysis-result").textContent = error.message; }
    });
    analysisWorker.subscribe(message => {
      if (message.type === "error") byId("log-progress").textContent = message.message;
    });
    autoConnect();
    router.start();
    return {pollState, connect, downloadLog, analysisWorker, direct, targetFlow, showView, showShotSubview, refreshBrewSettings, submitBrewSettings, refreshPumpInterface, refreshUartCapture, submitUartCapture, refreshFlowDebugCapture, submitFlowDebugCapture, refreshDisplayRotation, submitDisplayRotation, submitPumpInterface, loadShotPage, showStoredShot, refreshShotComparison};
  }

export {berlinMidnightUtcUs, createShotStatistics, groupStatistics,
  normalizeStatisticsShot, statisticsPeriodRange, summarizeStatistics}
  from "./shot-statistics.js";
