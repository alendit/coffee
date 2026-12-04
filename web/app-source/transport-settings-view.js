export function createPumpInterfaceState() {
  return {pumpInterface: {server: null, draft: "uart", dirty: false, pending: false,
    message: "Connect to load pump settings."}};
}

export function createTransportSettingsView(dependencies) {
  const {api, byId, controller, pumpInterfaceState, setIfChanged} = dependencies;
    function pumpInterfaceModeLabel(mode) {
      if (mode === "uart") return "UART";
      if (mode === "i2c") return "I²C";
      return "Unknown";
    }

    function renderPumpInterface(snapshot) {
      const state = pumpInterfaceState.pumpInterface;
      if (snapshot && typeof snapshot === "object") {
        state.server = snapshot;
        if (!state.dirty && !state.pending &&
            snapshot.interface_transition_pending !== true) {
          state.draft = snapshot.selected_interface_mode === "i2c" ?
            "i2c" : "uart";
        }
      }
      const current = state.server;
      const selected = current &&
        (current.selected_interface_mode === "uart" ||
         current.selected_interface_mode === "i2c") ?
        current.selected_interface_mode : null;
      const active = current &&
        (current.interface_mode === "uart" || current.interface_mode === "i2c") ?
        current.interface_mode : "unknown";
      const persisted = current &&
        current.interface_selection_persisted === true;
      const mismatch = selected !== null && active !== "unknown" &&
        selected !== active;
      const blocked = !controller.connected || !current ||
        current.shot_active === true || current.active_override === true ||
        current.idle_request_valid === true || current.idle_apply_pending === true ||
        current.set_ack_uncertain === true || current.recovery_pending === true ||
        current.interface_transition_pending === true || state.pending;
      byId("pump-interface-selected").textContent = selected === null ? "—" :
        pumpInterfaceModeLabel(selected) + (persisted ? "" : " · default, not saved");
      byId("pump-interface-active").textContent =
        pumpInterfaceModeLabel(active) + (current &&
          current.interface_connected === true ? " · responding" : " · unconfirmed");
      byId("pump-interface-summary").textContent =
        current && current.interface_transition_pending === true ? "Switching…" :
        active !== "unknown" ? pumpInterfaceModeLabel(active) :
        selected !== null ? pumpInterfaceModeLabel(selected) + " selected" :
        "Unavailable";

      const select = byId("pump-interface-mode");
      if (!state.dirty && !state.pending && state.draft)
        setIfChanged(select, "value", state.draft);
      select.disabled = blocked;
      const canApply = !blocked && Number.isInteger(current.idle_generation) &&
        current.idle_generation > 0 &&
        (state.dirty || !persisted || mismatch ||
         current.interface_connected !== true || Boolean(current.interface_error));
      const button = byId("pump-interface-save");
      button.disabled = !canApply ||
        (state.draft !== "uart" && state.draft !== "i2c");
      button.textContent = state.pending ? "Applying…" :
        mismatch ? "Retry transport switch" :
        !persisted ? "Save transport selection" : "Apply transport";

      const message = state.pending ? "Sending the idle-only request…" :
        current && current.interface_transition_pending === true ?
          "Switching interfaces; waiting for a valid response." :
        mismatch ? "The saved selection and confirmed active interface differ. Pump commands are held until the selected interface responds." :
        current && current.interface_error ?
          "Interface status: " + current.interface_error :
        current && current.interface_connected === true ? "" :
        state.message || "Waiting for a confirmed interface response.";
      byId("pump-interface-status").textContent = message;
    }

    function renderUartCapture(value) {
      byId("uart-capture-enabled").checked = value.enabled === true;
      byId("uart-capture-enabled").disabled = !controller.connected;
      byId("uart-capture-status").textContent = value.error || "";
    }

    async function refreshUartCapture() {
      renderUartCapture((await api("/v1/uart-capture")).value);
    }

    async function submitUartCapture() {
      const checkbox = byId("uart-capture-enabled");
      const enabled = checkbox.checked;
      checkbox.disabled = true;
      byId("uart-capture-status").textContent = "Saving…";
      try {
        renderUartCapture((await api("/v1/uart-capture", {method: "PUT",
          body: JSON.stringify({enabled})})).value);
      } catch (error) {
        byId("uart-capture-status").textContent = error.message;
      } finally { checkbox.disabled = !controller.connected; }
    }

    function renderFlowDebugCapture(value) {
      byId("flow-debug-capture-enabled").checked = value.enabled === true;
      byId("flow-debug-capture-enabled").disabled = !controller.connected;
      const drops = (value.dropped_shots || 0) +
        (value.dropped_decisions || 0) + (value.dropped_commands || 0);
      const storageErrors = value.storage_errors || 0;
      byId("flow-debug-capture-status").textContent = value.error ||
        value.storage_error || [drops && `${drops} dropped`,
          storageErrors && `${storageErrors} storage errors`].filter(Boolean).join(" · ");
    }

    async function refreshFlowDebugCapture() {
      renderFlowDebugCapture((await api("/v1/flow-debug-capture")).value);
    }

    async function submitFlowDebugCapture() {
      const checkbox = byId("flow-debug-capture-enabled");
      const enabled = checkbox.checked;
      checkbox.disabled = true;
      byId("flow-debug-capture-status").textContent = "Saving…";
      try {
        renderFlowDebugCapture((await api("/v1/flow-debug-capture", {
          method: "PUT", body: JSON.stringify({enabled})})).value);
      } catch (error) {
        byId("flow-debug-capture-status").textContent = error.message;
      } finally { checkbox.disabled = !controller.connected; }
    }

    async function refreshPumpInterface() {
      const response = await api("/v1/pump-interface");
      renderPumpInterface(response.value && response.value.status);
    }

    async function submitPumpInterface(event) {
      event.preventDefault();
      const state = pumpInterfaceState.pumpInterface;
      const current = state.server;
      if (!controller.connected || !current ||
          !Number.isInteger(current.idle_generation) ||
          current.shot_active === true || state.pending) {
        state.message = "Pump interface changes require the current idle state.";
        renderPumpInterface(current);
        return;
      }
      if (state.draft !== "uart" && state.draft !== "i2c") {
        state.message = "Choose UART or I²C.";
        renderPumpInterface(current);
        return;
      }
      state.pending = true;
      state.message = "";
      renderPumpInterface(current);
      try {
        await api("/v1/pump-interface", {method: "PUT",
          body: JSON.stringify({mode: state.draft,
            expected_idle_generation: current.idle_generation})});
        state.pending = false;
        state.dirty = false;
        state.message = "Request accepted; waiting for interface confirmation.";
        await refreshPumpInterface();
      } catch (error) {
        state.pending = false;
        state.message = error.message;
        renderPumpInterface(current);
        if (error && error.status === 409) {
          try { await refreshPumpInterface(); } catch (_) {}
        }
      }
    }

  return {pumpInterfaceModeLabel, renderPumpInterface, renderUartCapture, refreshUartCapture, submitUartCapture, renderFlowDebugCapture, refreshFlowDebugCapture, submitFlowDebugCapture, refreshPumpInterface, submitPumpInterface};
}
