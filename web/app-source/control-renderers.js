import {DIRECT_SIGNALS} from "./control-clients.js";

export function createControlRenderers(dependencies) {
  const {byId, controller, direct, directRows, document, outputStop, targetFlow, taskState} = dependencies;
    function renderDirect() {
      const state = direct.state();
      const enabled = controller.connected && state.available && !state.busy && !state.pending;
      const otherOwner = entry => entry.mode !== "auto" && entry.client_id !== direct.clientId;
      const describe = entry => !state.available || !controller.connected ? "Waiting for controller status" :
        entry.uncertain ? "Override outcome unknown · lease will expire" :
        entry.mode === "auto" ? "" :
        (otherOwner(entry) ? "Another browser · " : "Manual · ") +
          Math.ceil(entry.remaining_ms / 1000) + "s remaining";
      for (const signal of DIRECT_SIGNALS) {
        const row = directRows.get(signal.name), entry = state.signals[signal.name];
        row.select.value = entry.mode;
        row.select.disabled = !enabled || otherOwner(entry);
        row.status.textContent = describe(entry);
      }
      const heat = state.heat, heatEnabled = enabled && !otherOwner(heat);
      byId("control-heat-percent").disabled = !heatEnabled;
      byId("control-heat-apply").disabled = !heatEnabled;
      byId("control-heat-auto").disabled = !heatEnabled || heat.mode === "auto";
      byId("control-heat-status").textContent = !state.available || !controller.connected ? "Waiting for controller status" :
        heat.uncertain ? "Override outcome unknown · lease will expire" :
        heat.mode === "auto" ? "Auto" :
        (otherOwner(heat) ? "Another browser · " : "Manual " + heat.percent + "% · ") +
          Math.ceil(heat.remaining_ms / 1000) + "s remaining";
      byId("control-release").disabled = !enabled;
      byId("control-refresh").disabled = state.busy;
      byId("control-status").textContent = !controller.connected ?
        "Disconnected" : state.message;
      byId("control-status").dataset.error = String(state.failed || !controller.connected);
    }

    function renderOutputStop() {
      const current = outputStop.state();
      const config = current.snapshot;
      const enabled = byId("scale-output-stop-enabled");
      const runout = byId("scale-output-stop-runout");
      const delay = byId("scale-output-stop-delay");
      const recipe = taskState.taskView && taskState.taskView.recipe || {};
      const recipeTarget = Number.isFinite(recipe.target_output_g) ?
        recipe.target_output_g : null;
      const serverPending = config && config.pending_update;
      const persistenceState = config && config.settings_persistence_state;
      const persistenceLabel = persistenceState === "valid" || persistenceState === "default" ?
        "Applies next shot" :
        persistenceState === "pending" ? "Saving settings · next shot" :
        persistenceState === "saved_pending" ?
          "Saved; waiting for controller application" :
        persistenceState === "unknown" ? "Save outcome unknown · do not resend" :
        persistenceState === "corrupt" ? "Stored settings corrupt · defaults active" :
        persistenceState === "unavailable" ? "Persistent storage unavailable" :
        "Loading saved settings…";
      setIfChanged(byId("scale-output-stop-persistence"), "textContent",
        persistenceLabel);
      setIfChanged(byId("scale-output-stop-persistence"), "title",
        config && config.settings_persistence_error || "");
      setIfChanged(byId("task-stop-target"), "textContent", recipeTarget === null ? "—" :
        recipeTarget.toFixed(0) + " g");
      if (current.pending) {
        setIfChanged(enabled, "checked", current.pending.enabled === true);
        setIfChanged(runout, "value", String(current.pending.runout_g));
        setIfChanged(delay, "value", String(current.pending.delay_ms));
      } else if (serverPending) {
        setIfChanged(enabled, "checked", serverPending.enabled === true);
        setIfChanged(runout, "value", String(serverPending.runout_g));
        setIfChanged(delay, "value", String(serverPending.delay_ms));
      } else if (config && !current.dirty) {
        setIfChanged(enabled, "checked", config.enabled === true);
        setIfChanged(runout, "value", String(config.runout_g));
        setIfChanged(delay, "value", String(config.delay_ms));
      }
      const available = controller.connected && current.available &&
        recipeTarget !== null;
      const disabled = !available || current.busy || current.pending !== null ||
        !!serverPending;
      setIfChanged(enabled, "disabled", disabled);
      setIfChanged(runout, "disabled", disabled);
      setIfChanged(delay, "disabled", disabled);

      let status = current.failed ? current.message || "Update failed" :
        current.pending || current.dirty ?
        current.message.includes("Outcome unknown") ? "Outcome unknown · not resent." :
          current.pending && current.pending.reconciliationBlocked ? current.message :
            current.busy ? "Saving" : "Update pending" : "";
      if (!status && serverPending) {
        status = config.settings_persistence_state === "saved_pending" ?
          "Saved; waiting for controller application" : "Saving stop settings";
      }
      if (!status && !controller.connected) status = "Offline";
      else if (!status && !config) status = "Loading";
      else if (!status && recipeTarget === null) status = "Recipe target unavailable";
      else if (!status && !current.available) status = "Unavailable";
      else if (!status && config.state === "disabled") status = "Off";
      else if (!status && config.state === "waiting_for_idle") status = "On · after shot";
      else if (!status && config.state === "armed") status = "On · next shot";
      else if (!status && config.state === "monitoring") {
        status = Number.isFinite(config.output_g) ?
          config.output_g.toFixed(1) + " / " + recipeTarget.toFixed(1) + " g" : "On";
      } else if (!status && ["pulse_attempted", "pulse_requested"].includes(config.state)) {
        status = "Stopping";
      } else if (!status && config.state === "observed_stopped") status = "Stopped";
      else if (!status && config.state === "inhibited") status = "Unavailable for this shot";
      else if (!status) status = config.reason || "Waiting";
      const lastUnavailable = config && ["inhibited", "failed", "unknown"].includes(
        config.last_stop?.state);
      if (lastUnavailable && config.state === "armed" && !current.pending && !current.failed) {
        status = "On · last shot unavailable";
      }
      setIfChanged(byId("scale-output-stop-status"), "title",
        lastUnavailable ? config.last_stop.reason || "" : config?.reason || "");
      setIfChanged(byId("scale-output-stop-status"), "textContent", status);
      const stopError = String(current.failed || config &&
        (["failed", "unknown", "inhibited"].includes(config.state) ||
          config.state === "armed" && lastUnavailable));
      if (byId("scale-output-stop-status").dataset.error !== stopError) {
        byId("scale-output-stop-status").dataset.error = stopError;
      }
    }

    function targetFlowSettingsFromInputs(enabledValue =
        byId("target-flow-enabled").checked) {
      const read = id => {
        const text = byId(id).value.trim();
        if (text === "") return NaN;
        const value = Number(text);
        return Number.isFinite(value) ? value : NaN;
      };
      const current = targetFlow.state().snapshot?.settings || {};
      const values = {
        delay_ms: read("target-flow-delay"),
        drive_exponent: read("target-flow-drive-exponent"),
        pressure_coefficient_per_bar:
          read("target-flow-pressure-coefficient"),
        delay_learning_rate: current.delay_learning_rate ?? 0.1,
        log_flow_observation_noise_sd: read(
          "target-flow-observation-noise"),
        learning_window_shots: read("target-flow-learning-window"),
        max_pressure_mbar: Math.round(
          read("target-flow-max-pressure") * 1000),
        handoff_pressure_mbar: Math.round(
          read("target-flow-handoff-pressure") * 1000),
        flow_curve_cg_s: current.flow_curve_cg_s || [],
        pressure_curve_mbar: current.pressure_curve_mbar || [],
      };
      const ranges = {
        delay_ms: [0, 5000, true],
        drive_exponent: [0.1, 10, false],
        pressure_coefficient_per_bar: [0, 2, false],
        delay_learning_rate: [0, 1, false],
        log_flow_observation_noise_sd: [0.005, 1, false],
        learning_window_shots: [1, 10, true],
        max_pressure_mbar: [1000, 12000, true],
        handoff_pressure_mbar: [500, 12000, true],
      };
      for (const [name, [minimum, maximum, integer]] of Object.entries(ranges)) {
        if (!Number.isFinite(values[name]) || values[name] < minimum ||
            values[name] > maximum ||
            integer && !Number.isInteger(values[name])) return null;
      }
      return {enabled: enabledValue === true, ...values};
    }

    let targetFlowCalibrationTableSignature = null;
    function renderTargetFlow() {
      const current = targetFlow.state();
      const config = current.snapshot;
      const settings = config && config.settings &&
        typeof config.settings === "object" ? config.settings : config;
      const task = taskState.taskView;
      const panel = byId("target-flow-panel");
      const enabled = byId("target-flow-task-enabled");
      const settingsEnabled = byId("target-flow-enabled");
      const persistenceState = config && config.settings_persistence_state;
      const restoreError = config && config.settings_restore_error;
      const recipe = task && task.recipe && typeof task.recipe === "object" ?
        task.recipe : {};
      const recipeOutput = Number.isFinite(recipe.target_output_g) ?
        recipe.target_output_g : null;
      const recipeTime = Number.isFinite(recipe.target_time_s) ?
        recipe.target_time_s : null;
      const selectedTarget = recipeOutput !== null && recipeTime !== null &&
        recipeOutput > 0 && recipeTime > 0 ? recipeOutput / recipeTime : null;
      const displayTarget = config && config.shot_active === true ?
        config.target_valid === true && Number.isFinite(config.target_flow_g_s) ?
          config.target_flow_g_s : null : selectedTarget;
      const supportedView = task && ["ready", "brew", "result"].includes(task.view);
      setIfChanged(panel, "hidden", !supportedView);
      setIfChanged(byId("target-flow-recipe-target"), "textContent",
        Number.isFinite(displayTarget) ? displayTarget.toFixed(2) : "—");
      if (config && !current.dirty && !current.pending) {
        setIfChanged(enabled, "checked", config.enabled === true);
        setIfChanged(settingsEnabled, "checked", config.enabled === true);
        setIfChanged(byId("target-flow-delay"), "value",
          String(settings.delay_ms));
        setIfChanged(byId("target-flow-drive-exponent"), "value",
          String(settings.drive_exponent));
        setIfChanged(byId("target-flow-pressure-coefficient"), "value",
          String(settings.pressure_coefficient_per_bar));
        setIfChanged(byId("target-flow-observation-noise"), "value",
          String(settings.log_flow_observation_noise_sd));
        setIfChanged(byId("target-flow-learning-window"), "value",
          String(settings.learning_window_shots));
        setIfChanged(byId("target-flow-max-pressure"), "value",
          String(settings.max_pressure_mbar / 1000));
        setIfChanged(byId("target-flow-handoff-pressure"), "value",
          String(settings.handoff_pressure_mbar / 1000));
      }
      const calibration = config && config.calibration || {};
      const calibrationRunning = current.calibrationStarting ||
        calibration.state === "running";
      const disabled = !controller.connected || !current.available ||
        current.busy || current.pending !== null || calibrationRunning ||
        current.modelRefreshNeeded;
      setIfChanged(enabled, "disabled", disabled);
      setIfChanged(settingsEnabled, "disabled", disabled);
      for (const id of ["target-flow-delay",
          "target-flow-drive-exponent", "target-flow-pressure-coefficient",
          "target-flow-observation-noise",
          "target-flow-learning-window",
          "target-flow-max-pressure", "target-flow-handoff-pressure"]) {
        setIfChanged(byId(id), "disabled", disabled);
      }
      for (const [id, kind, label] of [
          ["target-flow-calibrate-flow", "flow", "Calibrate unobstructed flow"],
          ["target-flow-calibrate-pressure", "pressure", "Calibrate blind pressure"]]) {
        const button = byId(id);
        setIfChanged(button, "disabled", disabled || calibrationRunning);
        setIfChanged(button, "textContent",
          current.calibrationStarting ? "Starting…" :
          calibrationRunning && calibration.kind === kind ?
            "Running · " + (calibration.drive_percent || 0) + "%" : label);
      }
      const flowCurve = Array.isArray(settings.flow_curve_cg_s) ?
        settings.flow_curve_cg_s : [];
      const pressureCurve = Array.isArray(settings.pressure_curve_mbar) ?
        settings.pressure_curve_mbar : [];
      const calibrationTableSignature = JSON.stringify(
        [flowCurve, pressureCurve]);
      if (calibrationTableSignature !== targetFlowCalibrationTableSignature) {
        const rows = [];
        for (let index = 0; index < 10; index++) {
          const row = document.createElement("tr");
          const values = [String((index + 1) * 10),
            flowCurve.length === 10 ?
              (flowCurve[index] / 100).toFixed(2) : "—",
            pressureCurve.length === 10 ?
              (pressureCurve[index] / 1000).toFixed(2) : "—"];
          for (const value of values) {
            const cell = document.createElement("td");
            cell.textContent = value;
            row.appendChild(cell);
          }
          rows.push(row);
        }
        byId("target-flow-calibration-rows").replaceChildren(...rows);
        targetFlowCalibrationTableSignature = calibrationTableSignature;
      }
      const calibrationMessage = current.calibrationStarting ?
        "Starting calibration…" : calibrationRunning ?
        (calibration.kind === "flow" ? "Measuring unobstructed flow" :
          "Measuring blind-portafilter pressure") + " at " +
          (calibration.drive_percent || 0) + "% drive." :
        current.modelRefreshNeeded ? "Loading calibration…" :
        "Unobstructed flow: " + (flowCurve.length === 10 ? "ready" : "not calibrated") +
        " · blind pressure: " + (pressureCurve.length === 10 ? "ready" : "not calibrated");
      setIfChanged(byId("target-flow-calibration-status"), "textContent",
        calibration.error ? calibration.error : calibrationMessage +
          (Number.isFinite(config?.estimated_opv_mbar) &&
            config.estimated_opv_mbar > 0 ? " · estimated ceiling " +
            (config.estimated_opv_mbar / 1000).toFixed(1) + " bar" : "") +
          (Number.isFinite(config?.effective_pressure_limit_mbar) &&
            config.effective_pressure_limit_mbar > 0 ? " · effective limit " +
            (config.effective_pressure_limit_mbar / 1000).toFixed(1) + " bar" : ""));

      let status = current.failed ? current.message || "Update failed" :
        current.pending || current.dirty ?
          current.pending && current.pending.reconciliationBlocked ?
            current.message : current.message.toLowerCase().includes("unknown") ?
            "Outcome unknown · not resent." :
            current.busy ? "Saving" : "Update pending" : "";
      if (!status && persistenceState === "pending")
        status = "Saving target-flow settings…";
      else if (!status && persistenceState === "failed")
        status = "Settings accepted but not saved";
      else if (!status && persistenceState === "unknown")
        status = "Save outcome unknown · do not resend";
      else if (!status && persistenceState === "corrupt")
        status = "Stored settings corrupt · using defaults";
      else if (!status && persistenceState === "unavailable")
        status = "Persistent storage unavailable";
      else if (!status && restoreError)
        status = "Saved settings could not be restored";
      if (!status && !controller.connected) status = "Offline";
      else if (!status && !config) status = "Loading";
      else if (!status && !current.available) status = "Unavailable";
      else if (!status && config.enabled !== true) status = "Off";
      else if (!status) {
        const observed = config.observed_valid === true &&
          Number.isFinite(config.observed_flow_g_s) ?
          config.observed_flow_g_s.toFixed(2) + " g/s" : null;
        const effective = Number.isFinite(config.effective_percent) ?
          Math.round(config.effective_percent) + "%" : null;
        const acknowledged = config.acknowledged_valid === true &&
          Number.isFinite(config.acknowledged_percent) ?
          "ack " + Math.round(config.acknowledged_percent) + "%" : null;
        const detail = [
          Number.isFinite(displayTarget) ? "target " +
            displayTarget.toFixed(2) + " g/s" : "target unavailable",
          observed ? "observed " + observed : null,
          effective ? "desired " + effective : null,
          acknowledged,
        ].filter(Boolean).join(" · ");
        switch (config.state) {
          case "waiting_for_shot":
          case "next_shot":
            status = "On · next shot";
            break;
          case "waiting_for_first_drop":
            status = "Waiting for first drop";
            break;
          case "waiting_for_delay":
            status = "Waiting for pressure sample after first drop";
            break;
          case "waiting_for_flow":
            status = "Waiting for scale input · learning paused";
            break;
          case "stale_flow":
            status = config.reason === "pressure_stale" ?
              "Pressure stale · holding pump level" :
              "Scale flow stale · learning paused";
            break;
          case "manual_override":
            status = "Manual override · automatic adjustment paused";
            break;
          case "scale_changed":
            status = "Scale changed · paused for this shot";
            break;
          case "invalid_target":
            status = "Recipe target unavailable";
            break;
          case "at_limit":
            status = "Pump power limit";
            break;
          case "calibration_missing":
            status = "Calibration missing · run both calibrations";
            break;
          default:
            status = "Tracking";
        }
        if (detail) status += " · " + detail;
        const shotSettings = config.shot_settings;
        if (shotSettings && config.shot_active === true) {
          status += " · shot: delay " + shotSettings.delay_ms +
            " ms, exponent " + shotSettings.drive_exponent.toFixed(2) +
            ", pressure " + shotSettings.pressure_coefficient_per_bar
              .toFixed(3) + "/bar";
        }
        if (config.pressure_limited === true)
          status += " · pressure limit reducing drive";
        if (config.prediction_valid === true &&
            Number.isFinite(config.predicted_flow_g_s))
          status += " · predicted " + config.predicted_flow_g_s.toFixed(2) + " g/s";
        if (config.change_pending && config.shot_enabled === true) {
          status += " · changes apply next shot";
        }
      }
      const learning = config && config.learning;
      const learningStatus = learning && learning.valid === true ?
        "Posterior σ: exponent " + learning.drive_exponent_sigma.toFixed(3) +
        ", pressure " + learning.pressure_coefficient_sigma.toFixed(3) +
        "; delay evidence favors " + learning.delay_candidate_ms + " ms (" +
        (learning.delay_candidate_confidence * 100).toFixed(1) + "%); " +
        learning.independent_observations + " independent windows across " +
        learning.completed_shots + " completed shots." :
        "Posterior confidence is unavailable.";
      setIfChanged(byId("target-flow-learning-status"), "textContent",
        learningStatus);
      setIfChanged(byId("target-flow-status"), "title",
        config && (config.settings_restore_error ||
          config.settings_persistence_error || config.reason) ||
          current.message || "");
      setIfChanged(byId("target-flow-status"), "textContent", status);
      setIfChanged(byId("target-flow-settings-status"), "textContent", status);
      setIfChanged(byId("target-flow-settings-summary"), "textContent",
        !config || !current.available ? "Unavailable" :
          config.enabled !== true ? "Off" :
          config.state === "tracking" ? "Tracking" :
          config.shot_active ? "Active" : "Next shot");
      const flowError = String(current.failed ||
        !!restoreError || current.pending &&
          current.pending.reconciliationBlocked === true ||
        ["failed", "unknown", "corrupt", "unavailable"].includes(
          persistenceState) || config &&
          ["stale_flow", "scale_changed", "invalid_target", "at_limit"].includes(
            config.state));
      if (byId("target-flow-status").dataset.error !== flowError)
        byId("target-flow-status").dataset.error = flowError;
      if (byId("target-flow-settings-status").dataset.error !== flowError)
        byId("target-flow-settings-status").dataset.error = flowError;
    }

    function setIfChanged(element, property, value) {
      if (element[property] !== value) element[property] = value;
      return element;
    }

    function outputStopSettingsFromInputs() {
      const runout = byId("scale-output-stop-runout").value;
      const delay = byId("scale-output-stop-delay").value;
      return {runout_g: runout.trim() === "" ? null : Number(runout),
        delay_ms: delay.trim() === "" ? null : Number(delay)};
    }

    function setAttributeIfChanged(element, attribute, value) {
      const current = typeof element.getAttribute === "function" ?
        element.getAttribute(attribute) : element[attribute];
      if (current !== value) element.setAttribute(attribute, value);
    }

  return {renderDirect, renderOutputStop, targetFlowSettingsFromInputs, renderTargetFlow, setIfChanged, outputStopSettingsFromInputs, setAttributeIfChanged};
}
