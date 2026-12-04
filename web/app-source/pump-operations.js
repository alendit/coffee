export function createPowerState() {
  return {wakeStatus: null, wakeRequestSequence: 0, machinePower: null,
    powerSettingsDirty: false, powerActivityLastAt: 0,
    powerActivityPending: false};
}

export function createPumpOperations(dependencies) {
  const {api, browserWorkspace, byId, controller, pollState, powerState, pumpState, renderTaskView, setIfChanged, taskState} = dependencies;
    function taskRequestId(prefix) {
      powerState.wakeRequestSequence += 1;
      return prefix + "-" + Date.now().toString(36) + "-" +
        powerState.wakeRequestSequence.toString(36) + "-" +
        Math.random().toString(36).slice(2, 8);
    }

    async function sendTaskAction(action, fields = {}) {
      if (!controller.connected || taskState.taskActionBusy || pumpState.pumpStrengthBusy ||
          !controller.state?.runtime_id) return false;
      taskState.taskActionBusy = true;
      taskState.taskActionMessage = "";
      if (action === "override") taskState.overrideDraft = fields.enabled === true;
      renderTaskView(taskState.taskView);
      try {
        const response = await api("/v1/task-view/actions", {method: "POST",
          body: JSON.stringify({runtime_id: controller.state.runtime_id, action, ...fields})});
        taskState.taskActionMessage = "";
        if (response.value.task_view) {
          taskState.taskView = response.value.task_view;
          controller.state = {...controller.state, task_view: taskState.taskView};
          renderTaskView(taskState.taskView);
          browserWorkspace.publish().catch(() => {});
        }
        await pollState();
        return true;
      } catch (error) {
        taskState.taskActionMessage = error.status >= 400 && error.status < 500 ?
          error.message : "Outcome unknown · not resent.";
        renderTaskView(taskState.taskView);
        if (!error.status || error.status >= 500) await pollState();
        return false;
      } finally {
        taskState.taskActionBusy = false;
        if (action === "override") taskState.overrideDraft = null;
        renderTaskView(taskState.taskView);
      }
    }

    async function loadWakeStatus() {
      if (!controller.connected) {
        powerState.wakeStatus = null;
        byId("wake-config-status").textContent = "Offline";
        renderTaskView(taskState.taskView);
        return false;
      }
      try {
        const response = await api("/v1/wake");
        powerState.wakeStatus = {configured: response.value.configured === true,
          state: response.value.state || "idle"};
        byId("wake-config-status").textContent = powerState.wakeStatus.configured ?
          "Configured · URL hidden" : "Not configured";
        renderTaskView(taskState.taskView);
        return true;
      } catch (_error) {
        powerState.wakeStatus = null;
        byId("wake-config-status").textContent = "Wake status unavailable.";
        renderTaskView(taskState.taskView);
        return false;
      }
    }

    function renderMachinePower(value) {
      if (value && typeof value === "object") powerState.machinePower = value;
      const status = powerState.machinePower;
      const connected = controller.connected;
      for (const id of ["machine-power-enabled", "machine-power-host",
          "machine-power-device-id", "machine-power-no-shot",
          "machine-power-after-shot", "machine-power-save"]) {
        setIfChanged(byId(id), "disabled", !connected);
      }
      if (!powerState.powerSettingsDirty && status) {
        byId("machine-power-enabled").checked = status.enabled === true;
        byId("machine-power-host").value = status.host || "";
        byId("machine-power-device-id").value = status.expected_device_id || "";
        byId("machine-power-no-shot").value = status.no_shot_minutes || 60;
        byId("machine-power-after-shot").value = status.after_shot_minutes || 15;
        byId("machine-power-settings-status").textContent = status.storage_error ?
          "Saved settings are unavailable · check storage" :
          status.configured ? "Settings loaded" : "Set the Shelly host and device ID";
      } else if (!connected) {
        byId("machine-power-settings-status").textContent = "Connect to load power settings.";
      }
      byId("machine-power-output").textContent = status?.output === true ? "On" :
        status?.output === false ? "Off" : "Unknown";
      const stateLabels = {off: "Off", disabled: "Disabled",
        not_configured: "Needs setup", waiting: "Waiting", pending: "Checking",
        cutoff_ready: "Cutoff ready", blocked: "Waiting for safe state",
        unknown: "Status unknown", unavailable: "Unavailable"};
      byId("machine-power-state").textContent = stateLabels[status?.state] ||
        "Unavailable";
      const remaining = status?.remaining_seconds;
      byId("machine-power-remaining").textContent = Number.isInteger(remaining) ?
        Math.ceil(remaining / 60) + " min" : "—";
      const reasons = {machine_in_use: "Machine in use", native_state_unavailable:
        "Waiting for machine data", native_state_unknown: "Machine state unknown",
        native_telemetry_stale: "Waiting for fresh machine data",
        manual_state_unknown: "Manual control state unknown",
        switch_status_stale: "Waiting for fresh switch status",
        device_not_configured: "Shelly details needed", cutoff_pending:
        "Checking for new activity", idle_timeout_remaining: "Idle timeout running",
        switch_off: "Switch is off", disabled: "Automatic power-off disabled"};
      byId("machine-power-block").textContent =
        reasons[status?.blocking_reason] || status?.blocking_reason || "—";
      byId("machine-power-summary").textContent = status?.output === true ? "On" :
        status?.output === false ? "Off" : status?.configured ? "Waiting" : "Setup needed";
    }

    async function loadMachinePower() {
      if (!controller.connected) {
        renderMachinePower(null);
        return false;
      }
      try {
        const response = await api("/v1/power");
        powerState.machinePower = response.value;
        powerState.powerSettingsDirty = false;
        renderMachinePower(response.value);
        return true;
      } catch (_error) {
        byId("machine-power-settings-status").textContent = "Power settings unavailable.";
        return false;
      }
    }

    async function saveMachinePower(event) {
      event?.preventDefault?.();
      const current = powerState.machinePower;
      if (!controller.connected || !current || !controller.state?.runtime_id) return false;
      const noShot = Number(byId("machine-power-no-shot").value);
      const afterShot = Number(byId("machine-power-after-shot").value);
      if (!Number.isInteger(noShot) || noShot < 1 || noShot > 1440 ||
          !Number.isInteger(afterShot) || afterShot < 1 || afterShot > 1440) {
        byId("machine-power-settings-status").textContent = "Enter whole minutes from 1 to 1440.";
        return false;
      }
      byId("machine-power-save").disabled = true;
      byId("machine-power-settings-status").textContent = "Saving power settings…";
      const draft = {enabled: byId("machine-power-enabled").checked,
        host: byId("machine-power-host").value.trim(),
        expected_device_id: byId("machine-power-device-id").value.trim(),
        no_shot_minutes: noShot, after_shot_minutes: afterShot};
      try {
        const response = await api("/v1/power", {method: "PUT", body:
          JSON.stringify({runtime_id: controller.state.runtime_id,
            revision: current.revision, ...draft})});
        powerState.machinePower = response.value;
        powerState.powerSettingsDirty = false;
        renderMachinePower(response.value);
        byId("machine-power-settings-status").textContent = "Power settings saved.";
        return true;
      } catch (error) {
        byId("machine-power-settings-status").textContent = error.status === 409 ?
          "Settings changed elsewhere · draft kept. Reload to compare." :
          error.status >= 400 && error.status < 500 ?
            "Controller rejected these settings · draft kept." :
            "Save outcome unknown · draft kept.";
        return false;
      } finally {
        byId("machine-power-save").disabled = !controller.connected;
      }
    }

    function reportMachinePowerActivity(event) {
      if (!controller.connected || !controller.state?.runtime_id ||
          powerState.powerActivityPending || !event.target ||
          typeof event.target.closest !== "function" ||
          !event.target.closest("button,input,select,textarea,summary,a,[role=button],[tabindex]")) return;
      const now = Date.now();
      if (now - powerState.powerActivityLastAt < 1000) return;
      powerState.powerActivityLastAt = now;
      powerState.powerActivityPending = true;
      api("/v1/power/activity", {method: "POST", body: JSON.stringify({
        runtime_id: controller.state.runtime_id})}).catch(() => {}).finally(() => {
          powerState.powerActivityPending = false;
        });
    }

    async function sendWake() {
      if (!controller.connected || !controller.state?.runtime_id ||
          powerState.wakeStatus?.configured !== true || taskState.taskActionBusy) return false;
      taskState.taskActionBusy = true;
      const requestId = taskRequestId("wake");
      taskState.taskActionMessage = "";
      renderTaskView(taskState.taskView);
      try {
        await api("/v1/wake", {method: "POST", body: JSON.stringify({
          runtime_id: controller.state.runtime_id, request_id: requestId})});
        taskState.taskActionMessage = "Wake sent.";
        return true;
      } catch (error) {
        taskState.taskActionMessage = error.status >= 400 && error.status < 500 ?
          error.message : "Wake outcome unknown · not resent.";
        return false;
      } finally {
        taskState.taskActionBusy = false;
        renderTaskView(taskState.taskView);
      }
    }

    function renderHeaderIndicators(value) {
      const network = value && value.network || {};
      const wifi = byId("header-wifi");
      const wifiState = network.connected === true ? "connected" :
        network.connected === false ? "disconnected" : "unknown";
      wifi.dataset.state = wifiState;
      wifi.setAttribute("aria-label", "Wi-Fi " + wifiState);
      wifi.title = "Wi-Fi " + wifiState;
      const scale = value && value.scale || {};
      const started = scale.start_requested === true ||
        typeof scale.state === "string" && !["disabled", "unavailable"].includes(scale.state);
      const bluetoothState = scale.connected === true ? "connected" :
        started ? "enabled" : "disabled";
      const bluetooth = byId("header-bluetooth");
      bluetooth.dataset.state = bluetoothState;
      bluetooth.setAttribute("aria-label", "Bluetooth " + bluetoothState);
      bluetooth.title = "Bluetooth " + bluetoothState;
      const pressure = value && value.pressure || {};
      const pressureFresh = pressure.sample_valid === true &&
        pressure.sample_fresh === true &&
        Number.isFinite(pressure.filtered_pressure_bar);
      const pressureState = pressure.state === "fault" ? "fault" :
        pressureFresh ? "connected" : "stale";
      const pressureValue = pressureFresh ?
        " · " + pressure.filtered_pressure_bar.toFixed(1) + " bar" : "";
      const pressureCalibration = pressure.calibration_state === "uncommissioned" ?
        " · calibration uncommissioned" : "";
      const pressureLabel = "Pressure " + pressureState + pressureValue +
        pressureCalibration;
      const pressureIndicator = byId("header-pressure");
      pressureIndicator.dataset.state = pressureState;
      pressureIndicator.setAttribute("aria-label", pressureLabel);
      pressureIndicator.title = pressureLabel;
      const pump = value && value.task_view && value.task_view.pump_strength || {};
      const pumpConnected = pump.connected === true;
      const pumpError = typeof pump.error === "string" ? pump.error : "";
      const calibrationValid = pump.calibration_ready === true;
      const pumpState = pumpConnected ?
        calibrationValid && !pumpError ? "synced" : "unsynced" :
        "disconnected";
      const pumpIndicator = byId("header-pump");
      pumpIndicator.dataset.state = pumpState;
      const pumpDetail = pumpError ? " · " + pumpError : "";
      const pumpLabel = "Pump " + pumpState + pumpDetail;
      pumpIndicator.setAttribute("aria-label", pumpLabel);
      pumpIndicator.title = pumpLabel;
    }

  return {taskRequestId, sendTaskAction, loadWakeStatus, renderMachinePower, loadMachinePower, saveMachinePower, reportMachinePowerActivity, sendWake, renderHeaderIndicators};
}
