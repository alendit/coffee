export function createWorkspaceState() {
  return {analysis: null, selectedShot: 0, agentSelection: null,
    agentPresentation: null, agentPresentationTitle: "",
    pendingAutomaticAnalysis: null, customAnalysis: null};
}

export function createAnalysisWorker(WorkerClass, path) {
    const MAX_PENDING_MESSAGES = 8;
    if (typeof WorkerClass !== "function") throw new Error("Web Worker is unavailable");
    const worker = new WorkerClass(path || "analysis-worker.js?v=6");
    const pending = new Map();
    const listeners = new Set();
    let nextId = 1;
    worker.addEventListener("message", event => {
      const message = event.data || {};
      const workerRequestId = message.worker_request_id || message.request_id;
      const waiter = pending.get(workerRequestId);
      if (waiter) {
        pending.delete(workerRequestId);
        if (message.type === "error") waiter.reject(new Error(message.message));
        else waiter.resolve(message);
      }
      for (const listener of listeners) listener(message);
    });
    worker.addEventListener("error", event => {
      for (const waiter of pending.values()) waiter.reject(
        new Error(event.message || "Analysis worker failed"));
      pending.clear();
    });
    return {
      request(message) {
        if (pending.size >= MAX_PENDING_MESSAGES) {
          const error = new Error("Analysis Worker queue is full.");
          error.code = "worker_queue_full";
          return Promise.reject(error);
        }
        const requestId = nextId++;
        return new Promise((resolve, reject) => {
          pending.set(requestId, {resolve, reject});
          const payload = {...message, worker_request_id: requestId};
          if (payload.request_id === undefined) payload.request_id = requestId;
          worker.postMessage(payload);
        });
      },
      subscribe(listener) { listeners.add(listener); return () => listeners.delete(listener); },
      terminate() { worker.terminate(); pending.clear(); listeners.clear(); },
    };
  }

export function createBrowserWorkspace(analysisWorker, controller, workspaceState, document, sourceRefs, renderSelectedShot) {
    const runtimeId = "browser-" + Date.now().toString(36) + "-" +
      Math.random().toString(36).slice(2, 10);
    const sessions = new Map();
    const journal = new Map();
    let nextSession = 1;
    let updateInFlight = null;
    let updateDirty = false;
    let latestSnapshot = null;
    const framework = {id: "coffee-workspace", version: "1.0.0"};
    const areas = [
      {id: "controller", title: "Controller", summary: "Prepared controller snapshots."},
      {id: "analysis", title: "Analysis", summary: "Replaceable analysis in a Web Worker."},
      {id: "selection", title: "Selection", summary: "Separate user and agent selections."},
      {id: "presentation", title: "Presentation", summary: "Agent-authored shared presentation."},
    ];

    function applyView(view) {
      if (!view || typeof view !== "object") return;
      workspaceState.agentSelection = view.selection && view.selection.agent ?
        view.selection.agent.shot_index : null;
      workspaceState.agentPresentation = view.presentation && view.presentation.current;
      workspaceState.agentPresentationTitle = view.presentation && view.presentation.title || "";
      const title = document && document.getElementById("workspace-presentation-title");
      const value = document && document.getElementById("workspace-presentation-value");
      const selection = document && document.getElementById("workspace-agent-selection");
      const applySelection = document && document.getElementById("apply-agent-selection");
      if (title) title.textContent = workspaceState.agentPresentationTitle || "No agent presentation";
      if (selection) selection.textContent = workspaceState.agentSelection === null ||
        workspaceState.agentSelection === undefined ? "Agent selection: none" :
        "Agent selection: shot " + (workspaceState.agentSelection + 1);
      if (applySelection) applySelection.disabled = !Number.isInteger(workspaceState.agentSelection) ||
        !workspaceState.analysis || !workspaceState.analysis.shots ||
        workspaceState.agentSelection >= workspaceState.analysis.shots.length;
      if (value) {
        let rendered = "No presentation data.";
        try { rendered = JSON.stringify(workspaceState.agentPresentation, null, 2); }
        catch (_) { rendered = String(workspaceState.agentPresentation); }
        value.textContent = (rendered || "null").slice(0, 4000);
      }
    }

    function updateSnapshot() {
      latestSnapshot = {state: controller.state || {},
        user_selection: {shot_index: workspaceState.selectedShot}};
      updateDirty = true;
      if (updateInFlight) return updateInFlight;
      updateInFlight = (async () => {
        while (updateDirty) {
          updateDirty = false;
          await analysisWorker.request({type: "workspace.update", ...latestSnapshot});
        }
      })().finally(() => {
        updateInFlight = null;
        if (updateDirty) updateSnapshot().catch(() => {});
      });
      return updateInFlight;
    }

    return {
      workspace_id: "browser",
      runtime_id: runtimeId,
      describe(section) {
        if (section === "identity") return {workspace_id: "browser", runtime_id: runtimeId,
          language: {name: "JavaScript", runtime: "Web Worker"}};
        if (section === "areas") return areas.slice();
        if (section === "api") return {methods: ["describe", "areas", "openSession",
          "execute", "inspectResult", "reconcile", "closeSession"],
          code_bytes: 4096, execution: "Web Worker", cancellation: false};
        return {status: "ok", workspace_id: "browser", runtime_id: runtimeId,
          controller_connected: controller.connected === true,
          language: {name: "JavaScript", runtime: "Web Worker"},
          code_mode: {protocol: "coffee-browser-worker-code-v1",
            max_code_bytes: 4096, worker: true, cancellation: false},
          framework, area_names: areas.map(area => area.id),
          root_binding: "workspace",
          documentation_ref: "workspace.describe('api')",
          source_revision: runtimeId,
          instructions: "Discover areas through workspace.areas() and execute analysis in the Worker.",
          source_refs: ["app.js", "analysis-worker.js", ...sourceRefs],
          capabilities: ["eval", "contexts", "bounded-inspect",
            "request-journal", "workspace-framework", "source-slices"],
          limits: {code_bytes: 4096, output_characters: 2048,
            retained_handles: 8, request_journal: 16}};
      },
      areas() { return areas.slice(); },
      area(name) {
        const area = areas.find(item => item.id === name);
        if (!area) throw new Error("Workspace area does not exist.");
        return {describe(section) { return section ? {id: name, section} : area; }};
      },
      openSession() {
        if (sessions.size >= 3) return {status: "error", error: {code: "busy"}};
        const sessionId = "browser-session-" + nextSession++;
        sessions.set(sessionId, true);
        return {status: "ok", session_id: sessionId, runtime_id: runtimeId,
          workspace_id: "browser", context_id: "default"};
      },
      async execute(sessionId, code, expectedRuntime, requestId) {
        if (!sessions.has(sessionId)) throw new Error("Browser workspace session is not open.");
        if (expectedRuntime !== runtimeId) throw new Error("Browser workspace runtime changed.");
        if (typeof requestId !== "string" || !requestId || requestId.length > 128) {
          throw new Error("Browser workspace request identity is invalid.");
        }
        const previous = journal.get(requestId);
        if (previous) return {...previous, duplicate: true};
        const entry = {status: "pending", request_id: requestId,
          runtime_id: runtimeId, completion: "unknown"};
        journal.set(requestId, entry);
        while (journal.size > 16) journal.delete(journal.keys().next().value);
        try {
          const response = await analysisWorker.request({type: "workspace.execute",
            workspace_request_id: requestId, code});
          applyView(response.workspace);
          Object.assign(entry, response, {status: response.status,
            completion: response.completion});
          return entry;
        } catch (error) {
          entry.status = error.code === "worker_queue_full" ? "error" : "unknown";
          entry.completion = error.code === "worker_queue_full" ? "complete" : "unknown";
          entry.error = {code: error.code === "worker_queue_full" ? error.code :
            "outcome_unknown", message: String(error.message || error).slice(0, 240)};
          return entry;
        }
      },
      async inspectResult(handle, maxChars, expectedRuntime) {
        if (expectedRuntime !== runtimeId) throw new Error("Browser result runtime changed.");
        return analysisWorker.request({type: "workspace.inspect", handle,
          max_chars: maxChars});
      },
      reconcile(requestId, expectedRuntime) {
        if (expectedRuntime !== runtimeId) return {status: "runtime_changed",
          runtime_id: runtimeId, request_id: requestId};
        const entry = journal.get(requestId);
        if (!entry) return {status: "unknown", journal_status: "unavailable",
          reason: "not_retained", runtime_id: runtimeId, request_id: requestId};
        if (entry.status === "pending") return {status: "pending",
          runtime_id: runtimeId, request_id: requestId};
        return {status: "recorded", runtime_id: runtimeId,
          request_id: requestId, result: entry};
      },
      closeSession(sessionId) {
        if (!sessions.has(sessionId)) return {status: "unknown", session_id: sessionId};
        sessions.delete(sessionId);
        return {status: "disconnected", session_id: sessionId,
          runtime_id: runtimeId, effects_undone: false, execution_cancelled: false};
      },
      publish: updateSnapshot,
      selectUserShot(index) {
        workspaceState.selectedShot = index;
        return updateSnapshot();
      },
      applyAgentSelection() {
        const index = workspaceState.agentSelection;
        if (!Number.isInteger(index) || !workspaceState.analysis ||
            !workspaceState.analysis.shots || index >= workspaceState.analysis.shots.length) {
          return false;
        }
        workspaceState.selectedShot = index;
        if (typeof renderSelectedShot === "function") {
          renderSelectedShot();
        }
        return updateSnapshot();
      },
    };
  }
