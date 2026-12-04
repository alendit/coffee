export function createDisplayRotationState() {
  return {displayRotation: {server: null, message: "Connect to load orientation."}};
}

export function createDisplayRotationView(dependencies) {
  const {byId, controller, displayRotation, displayRotationState, setIfChanged} = dependencies;
  let displayRotationReadAt = 0;
    function renderDisplayRotation() {
      const state = displayRotation.state();
      const snapshot = state.snapshot || {};
      const geometry = snapshot.display_geometry || {};
      const labels = ["Portrait", "Landscape", "Portrait reversed",
        "Landscape reversed"];
      const applied = Number.isInteger(geometry.rotation) ? geometry.rotation :
        Number.isInteger(snapshot.applied_rotation) ? snapshot.applied_rotation : null;
      const select = byId("display-rotation-select");
      if (!state.dirty && !state.pending && Number.isInteger(state.draft)) {
        setIfChanged(select, "value", String(state.draft));
      }
      select.disabled = !controller.connected || !snapshot.runtime_id || state.busy ||
        Boolean(state.pending);
      byId("display-rotation-save").disabled = !controller.connected ||
        !snapshot.runtime_id || !state.dirty || state.busy || state.failed ||
        Boolean(state.pending);
      byId("display-rotation-retry").hidden = !(state.pending && state.pending.uncertain);
      byId("display-rotation-retry").disabled = !controller.connected || state.busy;
      byId("display-rotation-reload").hidden = !state.dirty || Boolean(state.pending);
      byId("display-rotation-reload").disabled = !controller.connected || state.busy;
      const desired = Number.isInteger(state.draft) ? labels[state.draft] : "Unavailable";
      const appliedLabel = applied === null ? "unconfirmed" : labels[applied];
      const applyError = Number.isInteger(geometry.error) && geometry.error !== 0;
      byId("display-rotation-summary").textContent = state.pending ? "Saving…" :
        applyError ? "Apply error" :
          applied === state.draft ? desired : desired + " · applying";
      const dimensions = geometry.width && geometry.height ?
        geometry.width + "×" + geometry.height : "dimensions unavailable";
      const detail = applied === null ? "Applied geometry is unavailable." :
        "Applied " + appliedLabel + " · " + dimensions +
          (geometry.pending === true ? " · applying" : "");
      byId("display-rotation-status").textContent =
        (state.message || "Connect to load orientation.") + " " + detail +
          (applyError ? " · native display error " + geometry.error : "");
      byId("display-rotation-status").title = snapshot.error || "";
    }

    async function refreshDisplayRotation(force = false) {
      const current = Date.now();
      const state = displayRotation.state();
      if (!force && !state.pending && current - displayRotationReadAt < 4000) return false;
      displayRotationReadAt = current;
      const result = await displayRotation.refresh();
      const latest = displayRotation.state();
      displayRotationState.displayRotation = {...displayRotationState.displayRotation,
        ...latest, server: latest.snapshot};
      renderDisplayRotation();
      return result;
    }

    async function submitDisplayRotation(event) {
      if (event) event.preventDefault();
      const state = displayRotation.state();
      if (!controller.connected || !state.snapshot || state.pending || !state.dirty) return;
      await displayRotation.submit();
      displayRotationState.displayRotation = {...displayRotationState.displayRotation,
        ...displayRotation.state(), server: displayRotation.state().snapshot};
      renderDisplayRotation();
    }

  return {renderDisplayRotation, refreshDisplayRotation, submitDisplayRotation};
}
