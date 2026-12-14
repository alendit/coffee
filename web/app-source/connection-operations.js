export function createConnectionOperations(dependencies) {
  const {api, byId, controller, document, loadMachinePower, loadWakeStatus, logState, monotonicNow, pollState, renderState, setInterval, setStatus, setTimeout} = dependencies;
    async function connect(url, token) {
      const connectionSequence = ++controller.connectionSequence;
      const requestSequence = ++controller.stateRequestSequence;
      controller.connection = {url: url.replace(/\/+$/, ""), token};
      controller.graphCursor = null;
      controller.graphRuntimeId = null;
      controller.graphs = null;
      setStatus("Connecting…", false);
      const requestStartedAtMs = monotonicNow();
      const response = await api("/v1/state");
      if (connectionSequence !== controller.connectionSequence ||
          requestSequence !== controller.stateRequestSequence) return;
      controller.connected = true;
      setStatus("Connected", true);
      renderState(response.value, requestStartedAtMs);
      await loadWakeStatus();
      await loadMachinePower();
      await refreshLogs();
    }

    async function autoConnect() {
      try {
        await connect("", "");
      } catch (error) {
        controller.connected = false;
        setStatus("Reconnecting · " + error.message, false);
      } finally {
        if (controller.timer === null) controller.timer = setInterval(pollState, 1200);
      }
    }

    async function refreshLogs() {
      const select = byId("log-file");
      const previous = select.value;
      select.replaceChildren();
      const result = await api("/v1/logs");
      logState.logFiles = result.value.files || [];
      for (const file of logState.logFiles) {
        const option = document.createElement("option");
        option.value = file.name;
        option.textContent = file.name + " · " + (file.size_bytes / 1024 / 1024).toFixed(2) + " MiB";
        option.dataset.size = file.size_bytes;
        select.appendChild(option);
      }
      if (!select.options.length) {
        const option = document.createElement("option");
        option.value = ""; option.textContent = "No capture files"; select.appendChild(option);
      }
      const active = controller.state && controller.state.data_plane &&
        controller.state.data_plane.active_path;
      if (Array.from(select.options).some(option => option.value === previous)) {
        select.value = previous;
      } else if (active && Array.from(select.options).some(option => option.value === active)) {
        select.value = active;
      } else if (select.options.length) {
        select.selectedIndex = select.options.length - 1;
      }
      select.disabled = !select.options.length || !select.value;
      byId("download-log").disabled = !select.value;
      byId("refresh-logs").disabled = false;
    }

    const delay = ms => new Promise(resolve => setTimeout(resolve, ms));

    async function waitForJob(jobId) {
      for (let attempt = 0; attempt < 100; attempt++) {
        const result = await api("/v1/jobs/" + jobId);
        if (result.value.state === "completed" || result.value.state === "failed") return result.value;
        await delay(50);
      }
      throw new Error("Controller job did not complete within five seconds.");
    }

    let shotReadQueue = Promise.resolve();
    async function runShotOperation(operation, args, wanted = () => true) {
      let path;
      if (operation === "page") {
        path = "/v1/shots?offset=" + args[0] + "&limit=" + args[1];
      } else if (operation === "statistics") {
        if (!Array.isArray(args) || args.length !== 6) {
          throw new Error("Invalid shot statistics request.");
        }
        const names = ["from_utc_us", "to_utc_us", "snapshot_rowid",
          "before_start_utc_us", "before_id", "limit"];
        const query = [];
        for (let index = 0; index < names.length; index++) {
          if (args[index] === null || args[index] === undefined) continue;
          query.push(encodeURIComponent(names[index]) + "=" +
            encodeURIComponent(String(args[index])));
        }
        path = "/v1/shots/statistics?" + query.join("&");
      } else if (operation === "recording" || operation === "history") {
        path = "/v1/shots/" + encodeURIComponent(args[0]) +
          "/recording?format=columns" + (operation === "history" ? "&view=history" : "");
      } else if (operation === "flow-debug") {
        path = "/v1/shots/" + encodeURIComponent(args[0]) +
          "/flow-debug?offset=" + args[1] + "&limit=4&batch=1";
      } else if (operation === "review") {
        path = "/v1/shots/" + encodeURIComponent(args[0]) + "/review";
      } else throw new Error("Unknown stored shot query.");
      const read = shotReadQueue.then(async () => {
        if (!wanted()) throw new Error("Shot selection changed.");
        return (await api(path)).value;
      });
      // One bounded read at a time, including primary and comparison loads.
      // A rejected read must not prevent the next selection from loading.
      shotReadQueue = read.catch(() => {});
      return read;
    }

    const shotPageSize = 8;
    const maxShotSamples = 100000;
    const maxShotScaleEvents = 100000;
    const maxShotPressureEvents = 100000;

  return {connect, autoConnect, refreshLogs, waitForJob, runShotOperation,
    shotPageSize, maxShotSamples, maxShotScaleEvents, maxShotPressureEvents,
    delay};
}
