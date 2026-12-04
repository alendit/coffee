export function createNavigationState() {
  return {view: "monitor", directVisible: false, settingsVisible: false};
}

export function createRecipeWakeView(dependencies) {
  const {analyzeLog, api, byId, controller, direct, displayRotationState, document,
    loadShotPage, navigationState, openRecipeLibrary, powerState, pumpInterfaceState,
    refreshBrewSettings, refreshDisplayRotation, refreshFlowDebugCapture, refreshPumpInterface,
    refreshUartCapture, renderBrewSettings, renderDirect, renderDisplayRotation,
    renderPumpInterface, renderTargetFlow, renderTaskView, setBrewSettingsMessage,
    shotState, shotStatisticsView, targetFlow, taskState,
    workspaceState} = dependencies;
    function validWakeUrl(value) {
      try {
        if (typeof value !== "string" || !value.length || value.length > 512 ||
            /[^\x21-\x7e\\#]/.test(value)) return false;
        const parsed = new URL(value);
        if (parsed.protocol !== "http:" || parsed.username || parsed.password || parsed.hash) return false;
        const hostname = parsed.hostname.toLowerCase().replace(/\.$/, "");
        if (["localhost", "homeassistant"].includes(hostname) || hostname.endsWith(".local")) return true;
        if (hostname.startsWith("[") && hostname.endsWith("]")) {
          const address = hostname.slice(1, -1);
          return address === "::1" || /^(fc|fd|fe[89ab])/i.test(address);
        }
        const octets = hostname.split(".").map(Number);
        return octets.length === 4 && octets.every(value => Number.isInteger(value) &&
          value >= 0 && value <= 255) && (octets[0] === 10 || octets[0] === 127 ||
          octets[0] === 192 && octets[1] === 168 ||
          octets[0] === 172 && octets[1] >= 16 && octets[1] <= 31);
      } catch (_error) { return false; }
    }

    async function saveWakeConfig(event) {
      event?.preventDefault?.();
      if (!controller.connected) return false;
      const url = byId("wake-url").value.trim();
      if (!validWakeUrl(url)) {
        byId("wake-config-status").textContent = "Enter a local HTTP URL.";
        return false;
      }
      byId("wake-save").disabled = true;
      byId("wake-config-status").textContent = "Saving · URL hidden…";
      try {
        const response = await api("/v1/wake", {method: "PUT",
          body: JSON.stringify({method: "POST", url})});
        powerState.wakeStatus = {configured: response.value.configured === true,
          state: response.value.state || "idle"};
        byId("wake-url").value = "";
        byId("wake-config-status").textContent = powerState.wakeStatus.configured ?
          "Saved · URL hidden" : "Not configured";
        renderTaskView(taskState.taskView);
        return true;
      } catch (error) {
        byId("wake-config-status").textContent = error.status >= 400 && error.status < 500 ?
          "Controller rejected the local URL." : "Save outcome unknown · URL hidden.";
        return false;
      } finally {
        byId("wake-save").disabled = !controller.connected;
      }
    }

    async function applyDirect(action, signal, value) {
      const request = direct.change(action, signal, value);
      renderDirect();
      await request;
      renderDirect();
    }

    async function showView(view) {
      if (typeof view === "boolean") view = view ? "control" : "monitor";
      if (!["monitor", "recipes", "settings", "shots", "control"].includes(view)) return;
      const leaving = navigationState.directVisible && view !== "control";
      navigationState.view = view;
      dependencies.onNavigation();
      if (view !== "shots") shotStatisticsView.leave();
      navigationState.directVisible = view === "control";
      navigationState.settingsVisible = view === "settings";
      byId("monitor-view").hidden = view !== "monitor";
      byId("recipes-view").hidden = view !== "recipes";
      byId("settings-view").hidden = view !== "settings";
      byId("shots-view").hidden = view !== "shots";
      byId("control-view").hidden = view !== "control";
      dependencies.flowModelFit.sync();
      byId("show-monitor").setAttribute("aria-pressed", String(view === "monitor"));
      byId("show-recipes").setAttribute("aria-pressed", String(view === "recipes"));
      byId("show-settings").setAttribute("aria-pressed", String(view === "settings"));
      byId("show-shots").setAttribute("aria-pressed", String(view === "shots"));
      byId("show-control").setAttribute("aria-pressed", String(view === "control"));
      if (leaving) await applyDirect("release");
      if (view === "recipes") await openRecipeLibrary();
      if (view !== "shots") {
        ++shotState.shotHistory.selectionSequence;
        ++shotState.shotHistory.comparisonSequence;
      }
      if (view === "monitor" && workspaceState.pendingAutomaticAnalysis && !document.hidden) {
        const filename = workspaceState.pendingAutomaticAnalysis;
        workspaceState.pendingAutomaticAnalysis = null;
        analyzeLog(filename, true, true).catch(() => {});
      }
      if (navigationState.directVisible) { await direct.refresh(); renderDirect(); }
      if (view === "shots") {
        if (shotState.shotHistory.subview === "statistics") {
          await shotStatisticsView.enter();
        } else if (!shotState.shotHistory.loaded) {
          await loadShotPage(true);
        } else {
          await dependencies.selectVisibleShot();
        }
      }
      if (navigationState.settingsVisible) {
        if (targetFlow.needsModelRefresh() || targetFlow.needsReconcile()) {
          await targetFlow.refresh();
          renderTargetFlow();
        }
        try { await refreshUartCapture(); }
        catch (error) { byId("uart-capture-status").textContent = error.message; }
        try { await refreshFlowDebugCapture(); }
        catch (error) { byId("flow-debug-capture-status").textContent = error.message; }
        try { await refreshBrewSettings(); }
        catch (error) {
          setBrewSettingsMessage(error.message);
          renderBrewSettings();
        }
        try { await refreshPumpInterface(); }
        catch (error) {
          pumpInterfaceState.pumpInterface.message = error.message;
          renderPumpInterface(pumpInterfaceState.pumpInterface.server);
        }
        try { await refreshDisplayRotation(true); }
        catch (error) {
          displayRotationState.displayRotation.message = error.message;
          renderDisplayRotation();
        }
      }
    }

  return {validWakeUrl, saveWakeConfig, applyDirect, showView};
}
