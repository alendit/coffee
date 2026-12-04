export function createScaleState(clientId) {
  return {scaleClientId: clientId, scaleRequestCounter: 0, scaleActionBusy: false,
    scaleTareRequestPending: false, scaleTareUnknown: false,
    scaleTareBaselineId: null, scaleActionMessage: "", scalePendingAction: null};
}

export function createScaleApi(dependencies) {
  const {byId, controller, document, fetcher, monotonicNow, pollState, root, scaleState} = dependencies;
    function setStatus(message, connected) {
      const item = byId("connection-status");
      item.textContent = message;
      item.dataset.state = connected ? "connected" : "disconnected";
    }

    function secondsText(microseconds) {
      return Number.isFinite(microseconds) && microseconds >= 0 ?
        (microseconds / 1e6).toFixed(1) + " s" : "—";
    }

    function renderLiveShotSummary(dataPlane, machineSnapshot, controllerStale = false) {
      if (controllerStale) {
        byId("live-shot-machine-time").textContent = "—";
        byId("live-shot-cup-time").textContent = "—";
        byId("live-shot-machine-state").textContent = "Controller status unavailable";
        byId("live-shot-cup-state").textContent = "Timing is stale while disconnected";
        return;
      }
      const phase = dataPlane.shot_live_phase || "idle";
      const start = dataPlane.shot_live_start_monotonic_us;
      const now = machineSnapshot.monotonic_us;
      const hasMachineEnd = dataPlane.shot_live_has_machine_end === 1 ||
        dataPlane.shot_live_has_machine_end === true;
      const end = dataPlane.shot_live_machine_end_us;
      const endpoint = phase === "machine" ? now : hasMachineEnd ? end : null;
      const onset = dataPlane.shot_live_has_cup_onset === 1 ||
        dataPlane.shot_live_has_cup_onset === true ? dataPlane.shot_live_cup_onset_us : null;
      const live = phase === "machine" || phase === "tail";
      byId("live-shot-machine-time").textContent = live && Number.isFinite(start) &&
        Number.isFinite(endpoint) ? secondsText(endpoint - start) : "—";
      byId("live-shot-cup-time").textContent = live && Number.isFinite(onset) &&
        Number.isFinite(now) ? secondsText(now - onset) : "—";
      const shotId = dataPlane.shot_live_id ? " · " + dataPlane.shot_live_id : "";
      byId("live-shot-machine-state").textContent = phase === "machine" ?
        "Machine running" + shotId : phase === "tail" ?
          "Machine ended · drip capture" + shotId : "No active recording";
      byId("live-shot-cup-state").textContent = Number.isFinite(onset) ?
        "Sustained cup onset confirmed" : live ?
          "Cup onset not confirmed" : "Cup onset unavailable";
    }

    function renderScaleStatus(scale) {
      scale = scale && typeof scale === "object" ? scale : {};
      const hasSample = controller.connected && scale.connected === true &&
        scale.sample_valid === true && Number.isFinite(scale.weight_cg);
      const nativeAgeMs = Number.isFinite(scale.sample_age_ms) ?
        Math.max(0, scale.sample_age_ms) : Infinity;
      const responseAgeMs = Number.isFinite(controller.stateReceivedAtMs) ?
        Math.max(0, monotonicNow() - controller.stateReceivedAtMs) : Infinity;
      const sampleAgeMs = nativeAgeMs + responseAgeMs;
      const freshForAction = hasSample && scale.sample_fresh === true && sampleAgeMs <= 1000;
      // The next 1.2 s state poll can arrive after the 1 s action freshness limit.
      // Keep that ordinary wait distinct from a genuinely stale reading.
      const recent = hasSample && scale.sample_fresh === true && sampleAgeMs <= 3000;
      const started = scale.start_requested === true;
      const unavailable = scale.state === "unavailable_until_reboot" ||
        scale.stage === "native_import";
      const canScan = ["ready", "selectable", "reconnecting"].includes(scale.state);
      const tare = scale.tare || {};
      const tarePending = ["queued", "submitted", "transport_complete"].includes(tare.state);
      const currentTareId = Number.isInteger(tare.request_id) ? tare.request_id : null;
      const newerTareVisible = scaleState.scaleTareBaselineId === null ?
        tare.state !== undefined && tare.state !== "none" :
          currentTareId !== null && currentTareId !== scaleState.scaleTareBaselineId;
      if (newerTareVisible) {
        scaleState.scaleTareRequestPending = false;
        scaleState.scaleTareUnknown = false;
        scaleState.scaleTareBaselineId = null;
      }
      const busy = scaleState.scaleActionBusy;
      const link = !controller.connected ? "Controller offline" : unavailable ?
        "Unavailable until reboot" : !started ? "Bluetooth off" :
          scale.connected === true ? "Scale connected" :
            String(scale.state || "starting").replaceAll("_", " ");
      byId("scale-link-state").textContent = link;
      byId("scale-weight").textContent = hasSample ?
        (scale.weight_cg / 100).toFixed(2) + " g" : "Unavailable";
      byId("scale-flow").textContent = hasSample && Number.isFinite(scale.reported_flow_cg_s) ?
        (scale.reported_flow_cg_s / 100).toFixed(2) + " g/s" : "Unavailable";
      byId("scale-weight-age").textContent = recent ? "" : hasSample ?
        "Reading out of date" : "No scale data";
      const timerText = Number.isFinite(scale.scale_timer_ms) ?
        (scale.scale_timer_ms / 1000).toFixed(1) + " s" : "unavailable";
      byId("scale-flow-detail").textContent = hasSample ?
        (recent ? "Scale timer " : "Last known timer ") + timerText :
        "";
      byId("scale-battery").textContent = hasSample && Number.isFinite(scale.battery_percent) ?
        scale.battery_percent + "%" : "—";
      byId("scale-telemetry-detail").textContent = hasSample ?
        (recent ? "" : "Last known · stale · ") +
          (Number.isFinite(scale.smoothing) ?
            scale.smoothing > 0 ? "Smoothing on" : "Smoothing off" : "Smoothing unavailable") :
        "";
      const remembered = scale.remembered_device || scale.selected_device;
      byId("scale-selected-device").textContent = remembered && remembered.address ?
        "Selected scale · " + remembered.address : "No scale selected";
      const tareMessages = {
        queued: "Tare queued",
        submitted: "Tare submitted · waiting for transport",
        transport_complete: "Transport complete · waiting for zero",
        verified: "Zero observed after tare",
        unknown: "Tare outcome unknown · not resent",
      };
      const tareStatus = byId("scale-tare-status");
      tareStatus.textContent = scaleState.scaleTareUnknown ?
        "Previous tare HTTP outcome is unknown. It was not resent; another request requires an explicit click." :
        tareMessages[tare.state] ||
          (tare.state === "none" ? scaleState.scaleTareRequestPending ?
            "Tare pending" : "" :
            "Tare state · " + tare.state);
      tareStatus.title = tare.state === "verified" ?
        "A later zero-weight sample was observed. This does not prove that the tare command caused it." : "";
      byId("scale-action-status").textContent = busy ?
        "Sending " + (scaleState.scalePendingAction || "scale") + "…" :
        scaleState.scaleActionMessage || "";
      byId("scale-start").disabled = !controller.connected || busy || started || unavailable;
      byId("scale-scan").disabled = !controller.connected || busy || !started ||
        !canScan || unavailable;
      byId("scale-tare").disabled = !controller.connected || busy || !freshForAction || tarePending ||
        scaleState.scaleTareRequestPending || unavailable;
      const candidates = Array.isArray(scale.candidates) && scale.state === "selectable" ?
        scale.candidates : [];
      const list = byId("scale-candidates");
      list.replaceChildren();
      for (const candidate of candidates) {
        if (!Number.isInteger(candidate.candidate_id) ||
            !Number.isInteger(candidate.scan_generation) ||
            typeof candidate.address !== "string") continue;
        const row = document.createElement("div");
        row.className = "scale-candidate";
        row.setAttribute("role", "listitem");
        const detail = document.createElement("span");
        const name = candidate.name || "BOOKOO scale";
        detail.textContent = name + " · " + candidate.address + " · RSSI " +
          (Number.isFinite(candidate.rssi) ? candidate.rssi + " dBm" : "—");
        const choose = document.createElement("button");
        choose.type = "button";
        choose.className = "secondary";
        choose.textContent = "Select this scale";
        choose.disabled = !controller.connected || busy;
        choose.addEventListener("click", () => submitScaleAction("select", {
          candidate_id: candidate.candidate_id,
          scan_generation: candidate.scan_generation,
        }));
        row.append(detail, choose);
        list.appendChild(row);
      }
    }

    function makeScaleRequestId() {
      scaleState.scaleRequestCounter += 1;
      return "s-" + Date.now().toString(36) + "-" +
        scaleState.scaleRequestCounter.toString(36) + "-" +
        Math.random().toString(36).slice(2, 8);
    }

    async function submitScaleAction(action, fields = {}) {
      if (!controller.connected || scaleState.scaleActionBusy ||
          action === "tare" && scaleState.scaleTareRequestPending ||
          !["start", "scan", "select", "tare"].includes(action)) return;
      scaleState.scaleActionBusy = true;
      scaleState.scalePendingAction = action;
      const requestId = makeScaleRequestId();
      const runtimeId = controller.state && controller.state.runtime_id;
      const body = {runtime_id: runtimeId, client_id: scaleState.scaleClientId,
        request_id: requestId, action};
      if (action === "select") {
        body.candidate_id = fields.candidate_id;
        body.scan_generation = fields.scan_generation;
      }
      if (action === "tare") {
        const priorTare = controller.state && controller.state.scale && controller.state.scale.tare;
        scaleState.scaleTareBaselineId = Number.isInteger(priorTare && priorTare.request_id) ?
          priorTare.request_id : null;
        scaleState.scaleTareRequestPending = true;
        scaleState.scaleTareUnknown = false;
      }
      scaleState.scaleActionMessage = "";
      renderScaleStatus(controller.state && controller.state.scale);
      let receipt = null;
      try {
        receipt = (await api("/v1/scale/actions", {
          method: "POST", body: JSON.stringify(body)})).value;
      } catch (postError) {
        if (Number.isInteger(postError.status) && postError.status < 500) {
          scaleState.scaleActionMessage = postError.message;
          if (action === "tare") {
            scaleState.scaleTareRequestPending = false;
            scaleState.scaleTareUnknown = false;
            scaleState.scaleTareBaselineId = null;
          }
        } else {
          const reconcilePath = "/v1/scale/requests/" + encodeURIComponent(requestId) +
            "?client_id=" + encodeURIComponent(scaleState.scaleClientId) +
            "&runtime_id=" + encodeURIComponent(runtimeId || "");
          try { receipt = (await api(reconcilePath)).value; }
          catch (_) { receipt = null; }
          if (!receipt || receipt.state === "not_found") {
            scaleState.scaleActionMessage = "Outcome unknown after the request timed out; status was checked and the action was not resent.";
            if (action === "tare") {
              scaleState.scaleTareRequestPending = false;
              scaleState.scaleTareUnknown = true;
            }
          } else {
            scaleState.scaleActionMessage = receipt.state === "unknown" ?
              "The controller reports an unknown action outcome. It was not resent." :
              "The controller reconciled the original " + action + " request.";
            if (action === "tare") {
              scaleState.scaleTareRequestPending = receipt.state === "completed";
              scaleState.scaleTareUnknown = false;
              if (receipt.state === "unknown") scaleState.scaleTareBaselineId = null;
            }
          }
        }
      }
      if (receipt && receipt.state === "completed") {
        if (action === "tare") scaleState.scaleTareRequestPending = true;
        scaleState.scaleActionMessage = action === "tare" ?
          "Manual tare request accepted once. Follow its transport and zero-observation status below." :
          action === "select" ? "Selected the explicitly chosen scale." :
            action === "scan" ? "Manual scan requested." : "Bluetooth start requested.";
      } else if (receipt && receipt.state === "unknown") {
        if (action === "tare") {
          scaleState.scaleTareRequestPending = false;
          scaleState.scaleTareUnknown = false;
          scaleState.scaleTareBaselineId = null;
          scaleState.scaleActionMessage = "Tare outcome is unknown and visible. It was not retried.";
        }
        scaleState.scaleActionMessage = "The " + action + " outcome is unknown. It was not resent.";
      }
      scaleState.scaleActionBusy = false;
      scaleState.scalePendingAction = null;
      renderScaleStatus(controller.state && controller.state.scale);
      await pollState();
    }

    async function api(path, options) {
      if (!controller.connection) throw new Error("Controller connection is unavailable.");
      const url = controller.connection.url;
      const token = controller.connection.token;
      const init = options || {};
      init.headers = {...init.headers};
      if (token) init.headers.Authorization = "Bearer " + token;
      if (init.body !== undefined) init.headers["Content-Type"] = "application/json";
      // Measured healthy state responses can exceed three seconds on this device.
      // Bound the entire response, including its body; every read must release its queue.
      const isLiveState = path.split("?")[0] === "/v1/state";
      const timeoutMs = isLiveState ? 8000 :
        path === "/v1/control" ? 4000 : 15000;
      const abort = new root.AbortController();
      const timeout = root.setTimeout(() => abort.abort(), timeoutMs);
      init.signal = abort.signal;
      try {
        const response = await fetcher(url + path, init);
        let value;
        try { value = await response.json(); }
        catch (error) {
          if (error?.name === "AbortError") throw error;
          throw new Error("Controller returned an invalid response.");
        }
        if (!response.ok) {
          const error = value.error || {};
          const message = typeof error === "string" ? error : error.message;
          const failure = new Error(message || ("Controller request failed (" + response.status + ")"));
          failure.status = response.status;
          failure.code = typeof error === "object" ? error.code : undefined;
          throw failure;
        }
        return {status: response.status, value};
      }
      catch (error) {
        if (error && error.name === "AbortError") {
          throw new Error(isLiveState ? "Controller health check timed out." :
            "Controller request timed out.");
        }
        throw error;
      }
      finally { root.clearTimeout(timeout); }
    }

  return {setStatus, secondsText, renderLiveShotSummary, renderScaleStatus, makeScaleRequestId, submitScaleAction, api};
}
