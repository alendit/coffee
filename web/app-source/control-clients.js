  const DIRECT_SIGNALS = [
    {name: "top_brew_led", label: "Top · brew", group: "lights"},
    {name: "middle_steam_led", label: "Middle · steam", group: "lights"},
    {name: "bottom_hot_water_led", label: "Bottom · hot water", group: "lights"},
    {name: "manometer_light", label: "Manometer (inferred mapping)", group: "lights"},
    {name: "brew_path_pump", label: "Pump", group: "actuators"},
    {name: "brew_path_valve", label: "Espresso valve", group: "actuators"},
    {name: "brew_button", label: "Brew button", group: "inputs"},
    {name: "steam_button", label: "Steam button", group: "inputs"},
    {name: "hot_water_button", label: "Hot-water button (inferred mapping)", group: "inputs"},
  ];

  // A lost mutation response is reconciled by identity, never resubmitted.
  function createDirectControlClient(api, clientId, now = () => Date.now()) {
    let snapshot = null, receivedAt = 0, busy = false, reading = false, pending = null, sequence = 0;
    let message = "Reading controller status…", failed = false;
    function accept(value) {
      snapshot = value;
      receivedAt = now();
      if (!pending) return;
      if (pending.runtime_id !== value.runtime_id) {
        pending = null;
        message = "Controller restarted. Read the current controls before applying again.";
        failed = true;
        return;
      }
      const receipt = (value.requests || []).find(item =>
        item.request_id === pending.request_id && item.client_id === clientId);
      if (!receipt || receipt.state === "unknown") return;
      pending = null;
      failed = receipt.state !== "accepted";
      message = failed ? (receipt.error && receipt.error.message || "Override was rejected.") :
        "Controller accepted the override.";
    }
    function state() {
      const age = Math.max(0, now() - receivedAt);
      const entry = value => {
        const remaining = Math.max(0, Number(value && value.remaining_ms || 0) - age);
        return remaining > 0 ? {...value, remaining_ms: remaining} :
          {mode: "auto", remaining_ms: 0, client_id: null, percent: null};
      };
      return {snapshot, busy, pending, message, failed,
        available: !!snapshot && snapshot.available === true && age < 5000,
        signals: Object.fromEntries(DIRECT_SIGNALS.map(signal =>
          [signal.name, entry(snapshot && snapshot.signals && snapshot.signals[signal.name])])),
        heat: entry(snapshot && snapshot.heat)};
    }
    async function refresh() {
      if (busy || reading) return;
      reading = true;
      const startingSequence = sequence;
      try {
        const response = await api("/v1/control");
        if (busy || sequence !== startingSequence) return;
        accept(response.value);
        if (!pending && !failed) message = response.value.available === true ?
          "Ready" : (response.value.reason || "Controls unavailable.");
      } catch (error) {
        if (busy || sequence !== startingSequence) return;
        snapshot = null;
        failed = true;
        message = error.message;
      } finally {
        reading = false;
      }
    }
    async function change(action, signal, value) {
      const current = state();
      if (busy || pending || !current.available) return false;
      const request = {runtime_id: snapshot.runtime_id, client_id: clientId,
        request_id: clientId + "-" + (++sequence), action};
      if (signal !== undefined) { request.signal = signal; request.value = value; }
      pending = request;
      busy = true;
      failed = false;
      message = "Applying…";
      try {
        const response = await api("/v1/control", {method: "POST", body: JSON.stringify(request)});
        accept(response.value);
        // A successful typed response is authoritative even if its journal is omitted.
        pending = null;
        message = action === "release" ? "Your controls returned to Auto." :
          action === "renew" ? "Manual overrides active." : "Controller accepted the override.";
        return true;
      } catch (error) {
        failed = true;
        if (error.status >= 400 && error.status < 500) {
          pending = null;
          message = error.message;
        } else {
          message = "Outcome unknown. Reading status; the request will not be sent again.";
        }
        return false;
      } finally {
        busy = false;
        if (pending) await refresh();
      }
    }
    function needsRenewal() {
      const current = state();
      return current.available && !busy && !pending && Object.values(current.signals).some(
        value => value.mode !== "auto" && !value.uncertain &&
          value.client_id === clientId && value.remaining_ms < 7000);
    }
    return {clientId, state, refresh, change, needsRenewal};
  }

  function createOutputStopClient(api, clientId, now = () => Date.now()) {
    let snapshot = null, pending = null, busy = false, reading = false;
    let dirty = false, failed = false, message = "";
    let sequence = 0;

    function reconcile(value) {
      snapshot = value;
      if (!pending || !value || typeof value !== "object") return;
      if (pending.runtime_id !== value.runtime_id) {
        pending = null;
        failed = true;
        message = "Controller restarted. Review the current stop choice.";
        return;
      }
      const receipt = Array.isArray(value.requests) ? value.requests.find(item =>
        item.request_id === pending.request_id && item.client_id === clientId) : null;
      if (receipt && receipt.state === "pending") {
        message = "Saving stop settings…";
      } else if (receipt && receipt.state === "saved_pending") {
        pending.reconciliationBlocked = true;
        message = "Settings saved; controller application is pending. Do not resend.";
      } else if (receipt && receipt.state === "accepted") {
        pending = null;
        dirty = false;
        failed = false;
        message = "Stop settings saved.";
      } else if (receipt && receipt.state === "failed") {
        pending = null;
        failed = true;
        message = receipt.error && receipt.error.message ||
          "Controller rejected the stop-at-output update.";
      } else if (Number.isInteger(value.revision) &&
                 value.revision > pending.expected_revision) {
        const matches = value.enabled === pending.enabled &&
          value.runout_g === pending.runout_g &&
          value.delay_ms === pending.delay_ms;
        pending = null;
        dirty = false;
        failed = !matches;
        message = matches ?
          "Stop settings saved." :
          "Another update changed stop settings. Review them.";
      } else if (receipt && receipt.state === "unknown") {
        pending.reconciliationBlocked = true;
        message = "Outcome still unknown. The request will not be resent.";
      }
    }

    function observe(value) {
      if (!value || typeof value !== "object") return;
      reconcile(value);
    }

    function state() {
      return {snapshot, pending, busy, dirty, failed, message,
        clientId, available: !!snapshot && snapshot.available === true};
    }

    function markDirty() {
      dirty = true;
      failed = false;
      message = "Applying to the next shot.";
    }

    async function refresh() {
      if (busy || reading) return;
      reading = true;
      try {
        const response = await api("/v1/auto-stop");
        reconcile(response.value);
        if (!pending && !dirty && !failed) message = "";
      } catch (error) {
        if (!pending) {
          failed = true;
          message = error.message;
        }
      } finally {
        reading = false;
      }
    }

    async function apply(enabled, runoutG, delayMs) {
      if (busy || pending || !snapshot || snapshot.available !== true ||
          typeof snapshot.runtime_id !== "string" ||
          !Number.isInteger(snapshot.revision)) return false;
      const requestId = "stop-" + now().toString(36) + "-" +
        Math.random().toString(36).slice(2, 7) + "-" +
        (++sequence).toString(36);
      const request = {runtime_id: snapshot.runtime_id, client_id: clientId,
        request_id: requestId, expected_revision: snapshot.revision,
        enabled: enabled === true, runout_g: runoutG,
        delay_ms: delayMs};
      pending = {...request};
      busy = true;
      failed = false;
      message = "Saving stop settings…";
      let shouldReconcile = false;
      try {
        const response = await api("/v1/auto-stop", {method: "POST",
          body: JSON.stringify(request)});
        reconcile(response.value);
        if (pending) shouldReconcile = true;
        return true;
      } catch (error) {
        const definitelyNotApplied =
          (error.status >= 400 && error.status < 500) ||
          ["service_busy", "control_worker_unavailable",
            "output_stop_unavailable", "invalid_output_stop_request",
            "invalid_output_stop_settings", "output_stop_storage_unavailable",
            "output_stop_storage_busy", "output_stop_update_pending",
            "output_stop_settings_unknown"].includes(error.code);
        if (definitelyNotApplied) {
          pending = null;
          failed = true;
          message = error.message;
          shouldReconcile = error.status === 409 || error.code === "service_busy";
        } else {
          failed = true;
          message = "Outcome unknown. Reading status; the update will not be resent.";
          shouldReconcile = true;
        }
        return false;
      } finally {
        busy = false;
        if (shouldReconcile) await refresh();
      }
    }

    function needsReconcile() {
      return pending !== null && !busy &&
        pending.reconciliationBlocked !== true;
    }

    return {clientId, state, observe, markDirty, refresh, apply,
      needsReconcile};
  }

  function createTargetFlowClient(api, clientId, now = () => Date.now()) {
    let snapshot = null, pending = null, busy = false, reading = false;
    let dirty = false, failed = false, message = "";
    let calibrationStarting = false;
    let modelRefreshNeeded = false;
    let sequence = 0, writeSequence = 0, activeWrite = null, readSequence = 0;
    let runtimeEpoch = 0;

    function reconcile(value) {
      const previous = snapshot;
      const hasCurves = value && value.settings &&
        Array.isArray(value.settings.flow_curve_cg_s) &&
        Array.isArray(value.settings.pressure_curve_mbar);
      const runtimeChanged = previous && value &&
        previous.runtime_id !== value.runtime_id;
      if (runtimeChanged) {
        runtimeEpoch++;
        readSequence++;
        reading = false;
      }
      const modelChanged = previous && value &&
        (previous.flow_model_revision !== value.flow_model_revision ||
         previous.calibration?.state === "running" &&
           value.calibration?.state !== "running");
      if (hasCurves) {
        modelRefreshNeeded = false;
      } else if (runtimeChanged || modelChanged ||
          !Array.isArray(previous?.settings?.flow_curve_cg_s) ||
          !Array.isArray(previous?.settings?.pressure_curve_mbar)) {
        modelRefreshNeeded = true;
      } else if (!modelRefreshNeeded && previous?.settings && value?.settings) {
        value = {...value, settings: {...value.settings,
          flow_curve_cg_s: previous.settings.flow_curve_cg_s,
          pressure_curve_mbar: previous.settings.pressure_curve_mbar}};
      }
      snapshot = value;
      if (!pending || !value || typeof value !== "object") return;
      if (pending.runtime_id !== value.runtime_id) {
        pending = null;
        dirty = false;
        failed = true;
        activeWrite = null;
        busy = false;
        message = "Target-flow outcome is unknown on the previous controller runtime. The request was not resent; review current settings before editing.";
        return;
      }
      const receipt = Array.isArray(value.requests) ? value.requests.find(item =>
        item.request_id === pending.request_id && item.client_id === clientId) : null;
      if (receipt && receipt.state === "pending") {
        message = "Saving target-flow settings…";
      } else if (receipt && receipt.state === "saved") {
        pending = null;
        dirty = false;
        failed = false;
        message = "Target-flow settings saved across restarts.";
      } else if (receipt && receipt.state === "failed") {
        pending = null;
        failed = true;
        message = receipt.error && receipt.error.message ||
          "Target-flow settings were accepted but not saved.";
      } else if (receipt && receipt.state === "unknown") {
        pending.reconciliationBlocked = true;
        message = "Outcome still unknown. The request will not be resent.";
      } else if (Array.isArray(value.requests) &&
                 Number.isInteger(value.revision) &&
                 value.revision > pending.expected_revision) {
        pending.reconciliationBlocked = true;
        message = "Flow settings changed without a matching save receipt. Review status; the request will not be resent.";
      }
    }

    function observe(value) {
      if (value && typeof value === "object") reconcile(value);
    }

    function state() {
      return {snapshot, pending, busy, dirty, failed, message, clientId,
        available: !!snapshot && snapshot.available === true,
        modelRefreshNeeded,
        calibrationBusy: snapshot?.calibration?.state === "running",
        calibrationStarting};
    }

    function markDirty() {
      dirty = true;
      failed = false;
      message = "Tuning changes apply next shot; disabling stops feedback now.";
    }

    async function refresh() {
      if (busy || reading) return;
      const readId = ++readSequence;
      const startedAtEpoch = runtimeEpoch;
      reading = true;
      try {
        const response = await api("/v1/auto-flow");
        if (readId !== readSequence || startedAtEpoch !== runtimeEpoch) return;
        reconcile(response.value);
        if (!pending && !dirty && !failed) message = "";
      } catch (error) {
        if (readId === readSequence && startedAtEpoch === runtimeEpoch && !pending) {
          failed = true;
          message = error.message;
        }
      } finally {
        if (readId === readSequence) reading = false;
      }
    }

    function needsModelRefresh() {
      return !!snapshot && snapshot.available === true &&
        (modelRefreshNeeded ||
        !Array.isArray(snapshot.settings?.flow_curve_cg_s) ||
         !Array.isArray(snapshot.settings?.pressure_curve_mbar));
    }

    async function startCalibration(kind) {
      if (busy || !snapshot || snapshot.available !== true ||
          typeof snapshot.runtime_id !== "string" ||
          !["flow", "pressure"].includes(kind) ||
          modelRefreshNeeded ||
          snapshot.calibration?.state === "running") return false;
      const startedAtEpoch = runtimeEpoch;
      const request = {runtime_id: snapshot.runtime_id, client_id: clientId,
        request_id: "cal-" + now().toString(36) + "-" +
          (++sequence).toString(36), kind};
      calibrationStarting = true;
      try {
        const response = await api("/v1/auto-flow/calibration", {
          method: "POST", body: JSON.stringify(request)});
        if (startedAtEpoch !== runtimeEpoch) return false;
        reconcile(response.value);
        return true;
      } catch (error) {
        if (startedAtEpoch !== runtimeEpoch) return false;
        failed = true;
        message = error.message;
        return false;
      } finally {
        calibrationStarting = false;
      }
    }

    async function apply(settings) {
      if (busy || pending || modelRefreshNeeded || !snapshot ||
          snapshot.available !== true ||
          typeof snapshot.runtime_id !== "string" ||
          !Number.isInteger(snapshot.revision) ||
          !settings || typeof settings !== "object") return false;
      const requestId = "flow-" + now().toString(36) + "-" +
        Math.random().toString(36).slice(2, 7) + "-" +
        (++sequence).toString(36);
      const request = {runtime_id: snapshot.runtime_id, client_id: clientId,
        request_id: requestId, expected_revision: snapshot.revision,
        settings: {...settings}};
      const writeId = ++writeSequence;
      activeWrite = writeId;
      pending = {...request};
      busy = true;
      failed = false;
      message = "Applying and saving target-flow settings…";
      let shouldReconcile = false;
      try {
        const response = await api("/v1/auto-flow", {method: "POST",
          body: JSON.stringify(request)});
        if (activeWrite !== writeId) return false;
        reconcile(response.value);
        if (activeWrite !== writeId) return false;
        shouldReconcile = pending !== null;
        return true;
      } catch (error) {
        if (activeWrite !== writeId) return false;
        const definitelyNotApplied =
          (error.status >= 400 && error.status < 500) ||
          ["service_busy", "control_worker_unavailable",
            "pump_flow_unavailable", "invalid_target_flow_request",
            "invalid_target_flow_settings"].includes(error.code);
        if (definitelyNotApplied) {
          pending = null;
          failed = true;
          message = error.message;
          shouldReconcile = error.status === 409 || error.code === "service_busy";
        } else {
          failed = true;
          message = "Outcome unknown. Reading status; the update will not be resent.";
          shouldReconcile = true;
        }
        return false;
      } finally {
        if (activeWrite === writeId) {
          activeWrite = null;
          busy = false;
          if (shouldReconcile) await refresh();
        }
      }
    }

    function needsReconcile() {
      return pending !== null && !busy;
    }

    return {clientId, state, observe, markDirty, refresh, apply,
      startCalibration, needsModelRefresh, needsReconcile};
  }

export {DIRECT_SIGNALS, createDirectControlClient, createOutputStopClient, createTargetFlowClient};
