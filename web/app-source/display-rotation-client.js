  function createDisplayRotationClient(api, now = () => Date.now()) {
    let snapshot = null, draft = 1, dirty = false, busy = false;
    let pending = null, failed = false, message = "Reading screen orientation…";
    let sequence = 0, reading = false;

    function state() {
      return {snapshot, draft, dirty, busy, pending, failed, message};
    }

    function valid(value) {
      return value && typeof value === "object" &&
        typeof value.runtime_id === "string" && value.runtime_id.length > 0 &&
        Number.isInteger(value.revision) && value.revision >= 0 &&
        Number.isInteger(value.rotation) && value.rotation >= 0 &&
        value.rotation <= 3;
    }

    function observe(value) {
      if (!valid(value)) return false;
      const previousRuntime = snapshot && snapshot.runtime_id;
      if (snapshot && previousRuntime === value.runtime_id &&
          value.revision < snapshot.revision) return false;
      snapshot = value;
      if (pending && pending.runtime_id !== value.runtime_id) {
        pending = null;
        draft = value.rotation;
        dirty = false;
        failed = true;
        message = "Controller restarted; loaded its saved orientation.";
      } else if (pending) {
        const job = value.job && value.job.request_id === pending.request_id ?
          value.job : null;
        if (job && ["queued", "running"].includes(job.state)) {
          message = "Saving orientation…";
        } else if (job && job.state === "failed") {
          pending = null;
          draft = value.rotation;
          dirty = false;
          failed = true;
          message = job.error && job.error.message || "Orientation was not saved.";
        } else if (job && job.state === "completed" ||
            value.revision > pending.expected_revision &&
            value.rotation === pending.rotation ||
            job && job.state === "unknown" &&
            value.rotation === pending.rotation) {
          pending = null;
          draft = value.rotation;
          dirty = false;
          failed = false;
          const geometry = value.display_geometry || {};
          message = geometry.pending === true ?
            "Orientation saved · waiting for the display owner." :
            value.apply_state === "unavailable" ?
              "Orientation saved · it will apply when the display owner is ready." :
              "Orientation saved.";
        } else if (job && job.state === "unknown") {
          pending = null;
          draft = value.rotation;
          dirty = false;
          failed = true;
          message = "Save outcome reconciled to the stored orientation; not resent.";
        }
      } else if (!dirty) {
        draft = value.rotation;
        failed = value.state === "unknown" || value.state === "unavailable";
        const geometry = value.display_geometry || {};
        message = geometry.pending === true ? "Applying saved orientation…" :
          value.error ? "Saved orientation · " + value.error :
            "Saved orientation loaded.";
      }
      return true;
    }

    async function refresh() {
      if (reading) return false;
      reading = true;
      try {
        observe((await api("/v1/display/settings")).value);
        return true;
      } catch (error) {
        failed = true;
        message = pending ?
          "Save outcome unknown · checking the saved orientation; not resent." :
          "Orientation unavailable · " + error.message;
        return false;
      } finally {
        reading = false;
      }
    }

    function setRotation(rotation) {
      if (!Number.isInteger(rotation) || rotation < 0 || rotation > 3) return false;
      if (busy || pending) return false;
      draft = rotation;
      dirty = !snapshot || rotation !== snapshot.rotation;
      failed = false;
      message = dirty ? "Unsaved orientation." : "Saved orientation selected.";
      return true;
    }

    async function send(request) {
      if (busy || !request) return false;
      busy = true;
      failed = false;
      message = "Saving orientation…";
      try {
        const receipt = (await api("/v1/display/settings", {
          method: "PUT", body: JSON.stringify(request)})).value;
        if (!receipt || receipt.request_id !== request.request_id) {
          pending = {...request, uncertain: true};
          failed = true;
          message = "Save outcome unknown · checking stored orientation; not resent.";
        } else if (receipt.state === "completed") {
          pending = null;
          dirty = false;
          draft = receipt.rotation;
          message = receipt.apply_state === "queued" ?
            "Orientation saved · waiting for the display owner." :
            "Orientation saved.";
        } else if (["queued", "running"].includes(receipt.state)) {
          pending = {...request, uncertain: false};
        } else {
          pending = {...request, uncertain: true};
          failed = true;
          message = "Save outcome unknown · checking stored orientation; not resent.";
        }
        await refresh();
      } catch (error) {
        if (error.status === 409 && ["stale_display_settings_revision",
            "display_settings_busy"].includes(error.code)) {
          pending = null;
          failed = true;
          message = "Settings changed; reload the saved orientation before applying.";
          await refresh();
        } else if (error.status >= 400 && error.status < 500) {
          pending = null;
          dirty = false;
          draft = snapshot ? snapshot.rotation : 1;
          failed = true;
          message = "Orientation was not saved · " + error.message;
        } else {
          pending = {...request, uncertain: true};
          failed = true;
          message = "Save outcome unknown · checking stored orientation; not resent.";
          await refresh();
        }
      } finally {
        busy = false;
      }
      return true;
    }

    function submit() {
      if (!snapshot || pending || busy || !dirty) return Promise.resolve(false);
      const request = {runtime_id: snapshot.runtime_id,
        request_id: "display-" + now().toString(36) + "-" +
          Math.random().toString(36).slice(2, 8) + "-" + (++sequence).toString(36),
        expected_revision: snapshot.revision, rotation: draft};
      pending = {...request, uncertain: false};
      return send(request);
    }

    function retry() {
      if (!pending || !pending.uncertain || busy) return Promise.resolve(false);
      return send({runtime_id: pending.runtime_id,
        request_id: pending.request_id,
        expected_revision: pending.expected_revision,
        rotation: pending.rotation});
    }

    function reload() {
      if (busy || pending) return false;
      dirty = false;
      failed = false;
      draft = snapshot ? snapshot.rotation : 1;
      message = "Reloading saved orientation…";
      return refresh();
    }

    return {state, observe, refresh, setRotation, submit, retry, reload};
  }

export {createDisplayRotationClient};
