  function createGraphSettingsClient(api, now = () => Date.now()) {
    let snapshot = null, desiredMask = 0x1f, pending = null;
    let dirty = false, busy = false, reading = false, failed = false;
    let message = "Reading graph choice…", sequence = 0, generation = 0;
    let staleRetries = 0;

    function state() {
      return {snapshot, mask: desiredMask, pending, dirty, busy, failed,
        message, available: !!snapshot};
    }

    function validSnapshot(value) {
      return value && typeof value === "object" &&
        typeof value.runtime_id === "string" && value.runtime_id.length > 0 &&
        Number.isInteger(value.revision) && value.revision >= 0 &&
        Number.isInteger(value.mask) && value.mask >= 0 && value.mask <= 0x1f;
    }

    function settlePending(value) {
      if (!pending || !validSnapshot(value)) return false;
      if (pending.runtime_id !== value.runtime_id) {
        pending = null;
        desiredMask = value.mask;
        dirty = false;
        failed = true;
        message = "Controller restarted; loaded its saved graph choice.";
        return true;
      }
      const job = value.job && value.job.request_id === pending.request_id ?
        value.job : null;
      if (job && job.state === "queued" || job && job.state === "running") {
        message = "Saving graph choice…";
        return false;
      }
      const readbackKnown = ["valid", "absent", "corrupt"].includes(value.state);
      const revisionAdvanced = value.revision > pending.expected_revision;
      if (job && job.state === "unknown" && !readbackKnown) {
        message = "Save outcome unknown · waiting for a committed readback; not resent.";
        failed = true;
        return false;
      }
      if (job && job.state === "failed") {
        pending = null;
        failed = true;
        desiredMask = value.mask;
        dirty = false;
        message = job.error && job.error.message || "Graph choice was not saved.";
        return true;
      }
      if (job && job.state === "completed" || revisionAdvanced && readbackKnown ||
          job && job.state === "unknown" && readbackKnown) {
        const request = pending;
        pending = null;
        const unknownMismatch = !!(job && job.state === "unknown" &&
          value.mask !== request.mask);
        failed = unknownMismatch && generation === request.generation;
        if (failed) {
          desiredMask = value.mask;
          dirty = false;
        } else if (dirty) {
          if (desiredMask === value.mask) dirty = false;
        } else {
          desiredMask = value.mask;
        }
        if (unknownMismatch && generation > request.generation) {
          message = "Committed readback loaded; applying the newer graph choice.";
        } else message = failed ?
          "Save outcome reconciled to the controller readback; not resent." :
          value.state === "corrupt" || value.state === "unavailable" ?
            "Using the controller fallback graph choice." : "Graph choice saved.";
        return true;
      }
      return false;
    }

    function observe(value) {
      if (!validSnapshot(value)) return false;
      const previousRuntime = snapshot && snapshot.runtime_id;
      if (snapshot && value.runtime_id === previousRuntime &&
          value.revision < snapshot.revision) return false;
      snapshot = value;
      if (pending && pending.runtime_id !== value.runtime_id) {
        settlePending(value);
      } else if (pending) {
        settlePending(value);
      } else if (!dirty) {
        desiredMask = value.mask;
        failed = value.state === "unknown";
        const diagnostic = value.error || value.job && value.job.error &&
          (value.job.error.message || value.job.error.code);
        if (value.state === "unknown") {
          message = "Save outcome unknown · showing the last committed choice.";
        } else if (value.state === "corrupt" || value.state === "unavailable") {
          message = "Using all graph lines · " + (value.error || value.state) + ".";
        } else if (diagnostic) {
          failed = true;
          message = "Graph choice not saved · " + diagnostic + ".";
        } else {
          failed = false;
          message = value.state === "default" || value.state === "absent" ?
            "All graph lines shown · default." : "Saved graph choice loaded.";
        }
      } else if (desiredMask === value.mask) {
        dirty = false;
        failed = false;
        message = "Graph choice saved.";
      } else if (previousRuntime && previousRuntime !== value.runtime_id) {
        desiredMask = value.mask;
        dirty = false;
        failed = true;
        message = "Controller restarted; loaded its saved graph choice.";
      }
      if (dirty && !pending && !busy && !failed) drain();
      return true;
    }

    async function refresh() {
      if (reading) return false;
      reading = true;
      try {
        const response = await api("/v1/graph-settings");
        observe(response.value);
        return true;
      } catch (error) {
        failed = true;
        message = pending ?
          "Save outcome unknown · committed choice unavailable; not resent." :
          "Graph choice unavailable · " + error.message;
        return false;
      } finally {
        reading = false;
      }
    }

    async function drain() {
      if (busy || pending || failed || !dirty || !snapshot) return false;
      if (desiredMask === snapshot.mask) {
        dirty = false;
        message = "Graph choice saved.";
        return true;
      }
      const request = {runtime_id: snapshot.runtime_id,
        request_id: "graph-" + now().toString(36) + "-" +
          Math.random().toString(36).slice(2, 8) + "-" +
          (++sequence).toString(36), expected_revision: snapshot.revision,
        mask: desiredMask};
      pending = {...request, generation};
      busy = true;
      failed = false;
      message = "Saving graph choice…";
      try {
        const response = await api("/v1/graph-settings", {method: "PUT",
          body: JSON.stringify(request)});
        const receipt = response.value;
        if (!receipt || receipt.request_id !== request.request_id) {
          message = "Save outcome unknown · reading committed choice; not resent.";
          failed = true;
        } else if (receipt.state === "completed") {
          pending = null;
          const revision = Number.isInteger(receipt.revision) ?
            receipt.revision : snapshot.revision;
          snapshot = {...snapshot, mask: receipt.mask, revision, state: "valid",
            job: receipt};
          if (desiredMask === snapshot.mask) dirty = false;
          message = "Graph choice saved.";
        } else if (receipt.state !== "queued" && receipt.state !== "running") {
          message = "Save outcome unknown · reading committed choice; not resent.";
          failed = true;
        }
      } catch (error) {
        if (error.status === 409 && ["stale_graph_settings_revision",
            "graph_settings_busy"].includes(error.code) && staleRetries < 1) {
          pending = null;
          staleRetries++;
          failed = false;
          message = "Rechecking the saved graph choice…";
          await refresh();
        } else if (error.status >= 400 && error.status < 500) {
          pending = null;
          desiredMask = snapshot ? snapshot.mask : 0x1f;
          dirty = false;
          failed = true;
          message = "Graph choice was not saved · " + error.message;
        } else {
          failed = true;
          message = "Save outcome unknown · reading committed choice; not resent.";
          await refresh();
        }
      } finally {
        busy = false;
      }
      if (pending && !failed) message = "Saving graph choice…";
      if (!pending && dirty && !failed) {
        if (desiredMask === snapshot.mask) dirty = false;
        else if (staleRetries <= 1) return await drain();
      }
      return true;
    }

    function setMask(mask) {
      if (!Number.isInteger(mask) || mask < 0 || mask > 0x1f) return false;
      generation++;
      staleRetries = 0;
      desiredMask = mask;
      dirty = pending ? mask !== pending.mask : !snapshot || mask !== snapshot.mask;
      failed = false;
      message = dirty ? "Saving graph choice…" : "Graph choice saved.";
      return dirty ? drain() : true;
    }

    return {state, observe, refresh, setMask};
  }

export {createGraphSettingsClient};
