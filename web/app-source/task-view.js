import {GRAPH_SERIES} from "./config.js";
import {cleaningFlushLabel, recordedPhases} from "./shot-profile.js";
import {drawSeries} from "./chart-rendering.js";
import {decodeTaskTrace} from "./shot-sharing-trace.js";
import {createShotInspector} from "./shot-inspector.js";

export function createTaskState() {
  return {taskView: null, taskActionMessage: "", taskActionBusy: false,
    overrideDraft: null};
}

export function createTaskView(dependencies) {
  const {byId, controller, graphSettings, monotonicNow, observeRecipeTask, powerState, pumpState, renderGraphSettings, renderOutputStop, renderPumpStrength, renderTargetFlow, sendTaskAction, setAttributeIfChanged, setIfChanged, taskState} = dependencies;
    let taskPointerStart = null;
    let profileKey, stages;
    const inspection = byId("task-shot-inspector");
    const inspect = createShotInspector(dependencies.document, inspection);
    function renderTaskView(task) {
      task = task && typeof task === "object" ? task : null;
      taskState.taskView = task;
      renderGraphSettings();
      const standby = task && task.view === "standby";
      const cleaningMode = !!task && task.timer_state === "cleaning";
      const steamMode = !!task && !cleaningMode &&
        task.steam_mode_known === true &&
        task.steam_mode === true && task.timer_state !== "shot" &&
        task.timer_state !== "cleaning";
      const steamView = steamMode && !["brew", "result", "history"].includes(task.view);
      const readyGraphView = !!task &&
        (["ready", "recipes", "plan"].includes(task.view) || steamView);
      const chart = !!task && (["brew", "result", "history"].includes(task.view) ||
        readyGraphView);
      const ready = readyGraphView;
      inspection.hidden = !chart || readyGraphView;
      setIfChanged(byId("live-chart"), "hidden", chart && !readyGraphView);
      setIfChanged(byId("task-chart-legend"), "hidden", chart && !readyGraphView);
      setIfChanged(byId("task-standby-view"), "hidden", !standby);
      setIfChanged(byId("task-ready-view"), "hidden", !ready);
      setIfChanged(byId("task-chart-view"), "hidden", !chart);
      setIfChanged(byId("task-standby-label"), "textContent", "standby");
      setIfChanged(byId("task-wake"), "disabled", !controller.connected ||
        powerState.wakeStatus?.configured !== true || taskState.taskActionBusy);
      setIfChanged(byId("wake-save"), "disabled", !controller.connected);
      if (!task) {
        setIfChanged(byId("task-cleaning-banner"), "hidden", true);
        setIfChanged(byId("task-action-status"), "textContent",
          "Task view unavailable.");
        observeRecipeTask(task);
        renderPumpStrength(task);
        return;
      }
      setIfChanged(byId("task-action-status"), "textContent",
        taskState.taskActionMessage || "");
      setIfChanged(byId("task-action-status"), "hidden",
        !taskState.taskActionMessage || steamView);
      const temperature = Number.isFinite(task.temperature_c) &&
        task.temperature_fresh === true ? task.temperature_c.toFixed(1) + " °C" : "—";
      setIfChanged(byId("task-temperature"), "textContent", temperature);
      setIfChanged(byId("task-task-steam"), "hidden", !steamView);
      setIfChanged(byId("task-cleaning-banner"), "hidden", !cleaningMode);
      setIfChanged(byId("task-cleaning-banner-flushes"), "textContent",
        cleaningFlushLabel(task));
      const recipe = task.recipe && typeof task.recipe === "object" ? task.recipe : {};
      setIfChanged(byId("task-recipe-name"), "textContent", recipe.name || "—");
      setIfChanged(byId("task-recipe-name-row"), "hidden", steamView);
      setIfChanged(byId("task-recipe-specs"), "hidden", steamView);
      setIfChanged(byId("task-steam-details"), "hidden", !steamView);
      const machineSnapshot = controller.state && controller.state.machine || {};
      const steamTarget = Number.isFinite(machineSnapshot.effective_target_temperature_c) ?
        machineSnapshot.effective_target_temperature_c : machineSnapshot.target_temperature_c;
      const steamHeater = Number.isFinite(task.heater_percent) ? task.heater_percent :
        machineSnapshot.heater_percent;
      setIfChanged(byId("task-steam-target"), "textContent",
        Number.isFinite(steamTarget) ? steamTarget.toFixed(1) + " °C" : "— °C");
      setIfChanged(byId("task-steam-heater"), "textContent",
        Number.isFinite(steamHeater) ?
          Math.max(0, Math.min(100, steamHeater)).toFixed(0) + "%" : "— %");
      setIfChanged(byId("task-steam-control"), "textContent",
        task.steam_override_enabled === true ?
          task.steam_override_active === true ? "Enabled · active" : "Enabled · paused" :
          task.steam_override_enabled === false ? "Disabled" : "Unavailable");
      setIfChanged(byId("task-dose"), "textContent",
        Number.isFinite(recipe.coffee_weight_g) ?
          recipe.coffee_weight_g.toFixed(0) + " g" : "— g");
      setIfChanged(byId("task-output"), "textContent",
        Number.isFinite(recipe.target_output_g) ?
          recipe.target_output_g.toFixed(0) + " g" : "— g");
      setIfChanged(byId("task-duration"), "textContent",
        Number.isFinite(recipe.target_time_s) ?
          recipe.target_time_s.toFixed(0) + " s" : "— s");
      setIfChanged(byId("task-recipe-temperature"), "textContent",
        Number.isFinite(recipe.target_temperature_c) ?
          recipe.target_temperature_c.toFixed(0) + " °C" : "— °C");
      const configuredPump = Number.isInteger(recipe.pump_strength_percent) &&
        recipe.pump_strength_percent >= 0 && recipe.pump_strength_percent <= 100 ?
          recipe.pump_strength_percent : 100;
      setIfChanged(byId("task-recipe-pump-strength"), "textContent",
        configuredPump + "%");
      setIfChanged(byId("task-recipe-preinfusion"), "textContent",
        recipe.preinfusion_enabled === true ?
          recipe.preinfusion_start_percent + "% · " +
          (recipe.preinfusion_target_pressure_mbar / 1000).toFixed(1) +
          " bar" + (recipe.pressurized_bloom_duration_s > 0 ?
            " · " + recipe.pressurized_bloom_duration_s + " s pressurized bloom" : "") +
          " · " + recipe.bloom_duration_s + " s pump-off bloom" : "Off");
      setIfChanged(byId("task-ready-target"), "textContent",
        Number.isFinite(task.target_temperature_c) ?
          task.target_temperature_c.toFixed(0) + " °C" : "— °C");
      const override = byId("task-temperature-override");
      setIfChanged(override, "checked",
        taskState.overrideDraft === null || taskState.overrideDraft === undefined ?
          task.recipe_override === true : taskState.overrideDraft);
      setIfChanged(byId("task-ready-target-controls"), "hidden", steamView);
      setIfChanged(override, "disabled", !controller.connected ||
        !(task.view === "ready" || task.view === "recipes") || taskState.taskActionBusy ||
        pumpState.pumpStrengthBusy);
      const readyCheck = byId("task-ready-check");
      const temperatureStatus = task.temperature_status ?? (task.ready === true ? "READY" : "");
      setIfChanged(readyCheck, "textContent", temperatureStatus);
      setIfChanged(readyCheck, "hidden", !ready || !temperatureStatus || steamView || cleaningMode);

      const stopTarget = Number.isFinite(recipe.target_output_g) ?
        recipe.target_output_g.toFixed(0) + " g" : "—";
      setIfChanged(byId("task-stop-target"), "textContent", stopTarget);
      setIfChanged(byId("task-stop-label"), "hidden", !ready || steamView);
      setIfChanged(byId("scale-output-stop-status"), "hidden", steamView);
      setIfChanged(byId("task-ready-controls"), "hidden", steamView);

      const recipeNav = task.view === "recipes";
      const historyNav = task.view === "history";
      setIfChanged(byId("task-open-history"), "hidden", task.view !== "ready");
      setIfChanged(byId("task-open-recipes"), "hidden", task.view !== "ready");
      setIfChanged(byId("task-open-history"), "disabled",
        !controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy);
      setIfChanged(byId("task-open-recipes"), "disabled",
        !controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy);
      for (const id of ["task-up-ready", "task-down-ready"]) {
        setIfChanged(byId(id), "hidden", !recipeNav);
        setIfChanged(byId(id), "disabled",
          !controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy);
      }
      for (const id of ["task-up-chart", "task-down-chart"]) {
        setIfChanged(byId(id), "hidden", !historyNav);
        setIfChanged(byId(id), "disabled",
          !controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy);
      }
      setIfChanged(byId("task-center-ready"), "disabled",
        !controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy);
      setIfChanged(byId("task-center-chart"), "disabled",
        !controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy ||
        task.view === "brew");

      const targetTemperature = Number.isFinite(task.target_temperature_c) ?
        task.target_temperature_c : null;
      const trace = decodeTaskTrace(task);
      const graphMask = graphSettings.state().mask;
      setIfChanged(byId("task-chart-recipe"), "textContent", recipe.name || "—");
      setIfChanged(byId("task-chart-heading"), "hidden", readyGraphView);
      setIfChanged(byId("task-temperature-legend"), "hidden",
        !(graphMask & 0x01));
      setIfChanged(byId("task-heat-legend"), "hidden",
        !(graphMask & 0x02));
      setIfChanged(byId("task-pump-legend"), "hidden",
        readyGraphView || !(graphMask & 0x04));
      setIfChanged(byId("task-flow-legend"), "hidden",
        readyGraphView || !(graphMask & 0x08));
      setIfChanged(byId("task-pressure-legend"), "hidden",
        readyGraphView || !(graphMask & 0x10));
      setIfChanged(byId("task-metrics"), "hidden", readyGraphView);
      setIfChanged(byId("task-chart-controls"), "hidden", readyGraphView);
      const preinfusionReason = task.preinfusion_failure_reason;
      const preinfusionReasonText = {
        pressure_unavailable: "Pressure unavailable",
        pressure_timeout: "Pressure target not reached · shot stopped",
        stop_request_failed: "Shot stop request failed",
        control_owner_conflict: "Pump or valve control conflict · shot stopped",
      }[preinfusionReason];
      const review = ["result", "history"].includes(task.view);
      const shotSummary = [Number.isFinite(task.yield_g) ? task.yield_g.toFixed(1) + " g" : "",
        preinfusionReasonText || (review ? task.review_stop : "")].filter(Boolean).join(" · ");
      setIfChanged(byId("task-chart-shot-state"), "textContent", shotSummary);
      const shotDetail = task.history_detail && typeof task.history_detail === "object" ?
        task.history_detail : null;
      const shotStartUtcUs = shotDetail && shotDetail.start_utc_us;
      const shotTimestamp = Number.isFinite(shotStartUtcUs) && shotStartUtcUs >= 0 ?
        new Date(shotStartUtcUs / 1000).toLocaleString() : task.view === "result" && task.timestamp || "—";
      setIfChanged(byId("task-chart-timestamp"), "textContent", shotTimestamp);
      setIfChanged(byId("task-chart-timestamp"), "hidden", !review);
      let chartTemperature = graphMask & 0x01 ? trace.temperature : [];
      let chartHeat = graphMask & 0x02 ? trace.heat : [];
      let chartPump = graphMask & 0x04 ? trace.pump : [];
      let chartTarget = graphMask & 0x01 ? targetTemperature : null;
      let chartPressure = graphMask & 0x10 ? trace.pressure : [];
      let chartXMin = 0, chartXMax = trace.targetSeconds;
      let timeLabel = seconds => Math.max(0, seconds).toFixed(0) + " s";
      let chartFlow = trace.flow;
      if (readyGraphView) {
        const machineSnapshot = controller.state && controller.state.machine || {};
        chartTarget = Number.isFinite(machineSnapshot.effective_target_temperature_c) ?
          machineSnapshot.effective_target_temperature_c :
          Number.isFinite(machineSnapshot.target_temperature_c) ?
            machineSnapshot.target_temperature_c : null;
        chartXMin = -59; chartXMax = 0;
        timeLabel = seconds => seconds === 0 ? "Now" : Math.round(seconds) + " s";
        const points = controller.graphs && controller.graphs.temperature &&
          controller.graphs.temperature.points;
        if (Array.isArray(points) && points.length) {
          const nowMs = Number.isFinite(machineSnapshot.monotonic_us) ?
            machineSnapshot.monotonic_us / 1000 : points[points.length - 1][0];
          // Cached graph timestamps are milliseconds; the ready axis is seconds.
          chartTemperature = points.map(point => [(point[0] - nowMs) / 1000,
            Number.isFinite(point[1]) ? point[1] : null]);
          chartHeat = points.map(point => [(point[0] - nowMs) / 1000,
            Number.isFinite(point[2]) ? point[2] : null]);
        } else {
          const temperatures = Array.isArray(machineSnapshot.temperature_graph_60s) ?
            machineSnapshot.temperature_graph_60s : [];
          const heaters = Array.isArray(machineSnapshot.heater_graph_60s) ?
            machineSnapshot.heater_graph_60s : [];
          const count = Math.max(temperatures.length, heaters.length);
          const xAt = index => count <= 1 ? 0 : -59 + index * 59 / (count - 1);
          chartTemperature = temperatures.map((value, index) => [xAt(index),
            Number.isFinite(value) ? value : null]);
          chartHeat = heaters.map((value, index) => [xAt(index),
            Number.isFinite(value) ? value : null]);
        }
        if (!(graphMask & 0x01)) chartTemperature = [];
        if (!(graphMask & 0x02)) chartHeat = [];
        chartPump = [];
        chartFlow = null;
        chartPressure = [];
      }
      if (!(graphMask & 0x01)) chartTarget = null;
      const minTemp = chartTarget === null ? undefined : Math.max(0, chartTarget - 20);
      const maxTemp = chartTarget === null ? undefined : chartTarget + 5;
      setAttributeIfChanged(byId("live-chart"), "aria-label", readyGraphView ?
        steamView ? "Original steam temperature and heater history" :
          "Ready temperature and heater history" :
        "Temperature, heat demand, pump request, scale-reported flow and pressure across recipe target time");
      const chartOptions = {xMin: chartXMin, xMax: chartXMax,
        alignTimeAxes: !readyGraphView,
        yMin: minTemp, yMax: maxTemp, unit: "°C", precision: 1, timeLabel,
        primaryLabel: "Temperature"};
      if (!readyGraphView) {
        const pumpStart = task.shot_loading ? null : task.pump_start_s ?? 0;
        // The normal-brew offset is measured from pump start. All plotted
        // phase boundaries use the request origin, just like the MCU chart.
        const brewStart = task.preinfusion_enabled ?
          Number.isFinite(task.normal_brew_start_s) && pumpStart !== null ?
            pumpStart + task.normal_brew_start_s : null : pumpStart;
        const recipe = task.recipe;
        const key = recipe?.profile_kind === "stages" ? JSON.stringify(
          [task.runtime_id, recipe.id, recipe.revision]) : null;
        if (key !== profileKey) {
          profileKey = key;
          stages = null;
          if (key) dependencies.recipeDetail(recipe.id, recipe.revision).then(detail => {
            if (profileKey === key && detail?.id === recipe.id && detail.revision === recipe.revision) {
              stages = detail.profile?.definition?.stages;
              renderTaskView(taskState.taskView);
            }
          }).catch(() => {});
        }
        const detail = task.history_detail || {recipe};
        const phases = {pumpStart, brewStart, preheat: pumpStart === null || pumpStart > 0,
          end: trace.observedSeconds,
          finishingStart: Number.isFinite(task.finishing_time) ?
            trace.observedSeconds - task.finishing_time : null,
          preinfusion: task.preinfusion_enabled};
        let events = detail.stage_trace;
        if (!events && task.stage_start_ms?.length) {
          events = task.stage_start_ms.slice(1).map((elapsed_ms, stage) =>
            ({elapsed_ms, stage, reason: "stage_exit", action: 1}));
          events.push({elapsed_ms: Math.max(task.stage_start_ms.at(-1),
            task.stage_end_ms ?? Math.round(1000 * ((phases.finishingStart ?? phases.end) - pumpStart))),
            stage: task.stage_start_ms.length - 1, reason: "observed"});
        }
        chartOptions.phases = recordedPhases({...detail, stage_definitions: stages,
          stage_trace: events}, phases);
        const samples = trace.inspection;
        const span = review ? trace.observedSeconds :
          Math.max(20, (Math.floor(trace.observedSeconds / 5) + 2) * 5);
        inspect({...detail, id: detail.id || task.shot_id || recipe?.id, active_stage: task.active_stage,
          binSeconds: trace.binSeconds, pressureTargets: samples.target,
          start_monotonic_us: 1 + pumpStart * 1e6, requested_monotonic_us: 1,
          stage_definitions: stages, stage_trace: events, binned: true},
          chartOptions.phases, span, [
            ["Pressure", samples.pressure, "bar", "#157ab4", graphMask & 16],
            ["Pump request", samples.pump, "%", "#815bb0", graphMask & 4, true],
            ["Cup weight", samples.weight, "g", "#148879", true],
            ["Reported flow", samples.flow, "g/s", "#54768b", graphMask & 8],
            ["Temperature", samples.temperature, "°C", "#527c6c", graphMask & 1, true],
            ["Heater request", samples.heater, "%", "#956536", graphMask & 2, true],
          ]);
        chartOptions.pumpStart = pumpStart;
      }
      if (graphMask & 0x02) chartOptions.secondary = {
        rows: chartHeat, color: "#956536", label: "Heat demand"};
      if (!readyGraphView && graphMask & 0x04) chartOptions.secondaryOverlays = [{
        rows: chartPump, color: "#8b6fb1", label: "Pump request"}];
      if (!readyGraphView && graphMask & 0x08) chartOptions.tertiary = {
        rows: chartFlow, color: "#54768b", label: "Flow", precision: 2};
      if (!readyGraphView && graphMask & 0x10) chartOptions.pressure = {
        rows: chartPressure, color: "#c14a90", label: "Pressure"};
      drawSeries(byId("live-chart"), chartTemperature, chartTarget,
        "#527c6c", chartOptions);
      const visibleGraphNames = GRAPH_SERIES.filter(item =>
        graphMask & item.bit && (!readyGraphView || item.bit & 0x03))
        .map(item => item.key === "heat" ? "heat demand" :
          item.key === "pump" ? "pump request" : item.key);
      setAttributeIfChanged(byId("live-chart"), "aria-label", readyGraphView ?
        visibleGraphNames.length ? (steamView ? "Steam graph of " : "Ready graph of ") +
          visibleGraphNames.join(", ") : "No ready graph lines selected" :
        visibleGraphNames.length ? "Graph of " + visibleGraphNames.join(", ") +
          " across recipe target time" : "No graph lines selected");
      const total = Number.isFinite(task.total_duration_s) ?
        task.total_duration_s.toFixed(1) + " s" : "—";
      const coffee = Number.isFinite(task.coffee_duration_s) ?
        task.coffee_duration_s.toFixed(1) + " s" : "—";
      const average = Number.isFinite(task.average_flow_g_s) ?
        task.average_flow_g_s.toFixed(2) + " g/s" : "—";
      setIfChanged(byId("task-total-duration"), "textContent", total);
      setIfChanged(byId("task-coffee-duration"), "textContent", coffee);
      setIfChanged(byId("task-average-flow"), "textContent", average);
      const liveShot = task.view === "brew";
      const pumpStatus = task.pump_strength &&
        typeof task.pump_strength === "object" ? task.pump_strength : {};
      const pumpRequest = liveShot &&
        pumpStatus.action_context?.kind === "shot" &&
        Number.isInteger(pumpStatus.requested_percent) &&
        pumpStatus.requested_percent >= 0 && pumpStatus.requested_percent <= 100 ?
          pumpStatus.requested_percent.toFixed(0) + "%" : "—";
      const pressureStatus = controller.state && controller.state.pressure || {};
      const pressure = liveShot && pressureStatus.sample_valid === true &&
        pressureStatus.sample_fresh === true &&
        Number.isFinite(pressureStatus.filtered_pressure_bar) ?
          pressureStatus.filtered_pressure_bar.toFixed(1) + "bar" : "—";
      setIfChanged(byId("task-pump-request"), "textContent", pumpRequest);
      setIfChanged(byId("task-pressure"), "textContent", pressure);
      setIfChanged(byId("task-live-metrics"), "hidden", !liveShot);
      renderOutputStop();
      renderTargetFlow();
      observeRecipeTask(task);
      renderPumpStrength(task);
    }

    function taskSwipe(event) {
      if (!event || event.button > 0 || taskState.taskActionBusy ||
          !taskState.taskView || !controller.connected) return;
      const target = event.target || {};
      if (["button", "input", "select", "textarea", "summary"].includes(
          String(target.tagName || "").toLowerCase()) || target.id === "live-chart") return;
      if (event.type === "pointerdown") {
        taskPointerStart = {x: event.clientX, y: event.clientY,
          at: monotonicNow()};
        return;
      }
      const start = taskPointerStart;
      taskPointerStart = null;
      if (!start || monotonicNow() - start.at > 1200) return;
      const dx = event.clientX - start.x, dy = event.clientY - start.y;
      const threshold = 42;
      let action = null;
      if (target.closest?.(".uplot")) return;
      if (Math.abs(dx) >= threshold && Math.abs(dx) > Math.abs(dy) * 1.2 &&
          taskState.taskView.view === "ready") action = dx > 0 ? "right" : "left";
      else if (Math.abs(dy) >= threshold && Math.abs(dy) > Math.abs(dx) * 1.2 &&
          ["recipes", "history"].includes(taskState.taskView.view)) {
        action = dy < 0 ? "up" : "down";
      }
      if (action) sendTaskAction(action).catch(() => {});
    }

    const taskPanel = byId("task-view-panel");
    taskPanel.addEventListener("pointerdown", taskSwipe);
    taskPanel.addEventListener("pointerup", taskSwipe);

  return {renderTaskView};
}
