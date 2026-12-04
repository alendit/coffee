import {BREW_SETTING_FIELDS, mergeBrewTemperatureConfig,
  prepareBrewTemperatureRequest} from "./config.js";

export function createBrewSettingsView(dependencies) {
  const {api, byId, controller, document, setAttributeIfChanged} = dependencies;
  const brewSettingsState = {brewSettings: {server: null, draft: {}, dirty: false,
    pending: null, enabledDraft: false, steamEnabledDraft: false,
    preheatEnabledDraft: false, message: null}};
  const brewSettingInputs = new Map();

  function brewInputValue(input) {
    if (input.type === "checkbox") return String(Number(input.checked));
    if (input.type === "time" && input.value) {
      const [hours, minutes] = input.value.split(":").map(Number);
      return String(hours * 60 + minutes);
    }
    return input.value;
  }

  function bindBrewFormControls() {
    for (const field of BREW_SETTING_FIELDS) {
      let input = field.inputId ? byId(field.inputId) : null;
      if (!input) {
        const row = document.createElement("div"); row.className = "settings-field";
        const label = document.createElement("label");
        label.htmlFor = "brew-setting-" + field.key;
        label.textContent = field.label + (field.unit ? " · " + field.unit : "");
        input = document.createElement("input");
        input.id = label.htmlFor; input.type = "number"; input.step = String(field.step);
        input.min = String(field.min); input.max = String(field.max); input.required = true;
        row.append(label, input);
        const group = field.key.startsWith("steam_") ? "steam-settings-fields" :
          field.key.startsWith("preheat_") ? "preheat-settings-fields" :
            "brew-settings-fields";
        byId(group).appendChild(row);
      }
      input.addEventListener(input.type === "checkbox" ? "change" : "input", () => {
        const state = brewSettingsState.brewSettings;
        if (!state.dirty && state.server) {
          state.baseRevision = state.server.revision;
          state.baseRuntimeId = state.server.runtime_id;
        }
        state.dirty = true;
        state.rawDraft = state.rawDraft || {};
        const raw = brewInputValue(input);
        state.rawDraft[field.key] = raw;
        if (raw !== "" && Number.isFinite(Number(raw))) {
          state.draft[field.key] = Number(raw);
        }
        state.message = "Unsaved settings";
        renderBrewSettings(state.server);
      });
      brewSettingInputs.set(field.key, input);
    }
    for (const [id, field, disable] of [
        ["brew-enabled", "enabledDraft", disableBrewRuntime],
        ["brew-steam-enabled", "steamEnabledDraft", disableSteamRuntime],
        ["brew-preheat-enabled", "preheatEnabledDraft", disablePreheatRuntime]]) {
      byId(id).addEventListener("change", event => {
        const state = brewSettingsState.brewSettings;
        const wasEnabledDraft = state[field] === true;
        if (!state.dirty && state.server) {
          state.baseRevision = state.server.revision;
          state.baseRuntimeId = state.server.runtime_id;
        }
        state[field] = event.target.checked;
        state.dirty = true;
        state.message = "Unsaved settings";
        renderBrewSettings(state.server);
        const serverField = field === "enabledDraft" ? "enabled" :
          field === "steamEnabledDraft" ? "steam_enabled" : "preheat_enabled";
        if (!event.target.checked && state.server &&
            (state.server[serverField] === true || wasEnabledDraft)) {
          disable(state).catch(error => {
            state.message = field === "enabledDraft" ? "Disable failed: " + error.message :
              field === "steamEnabledDraft" ?
                "Steam override disable failed: " + error.message :
                "Preheat override disable failed: " + error.message;
            renderBrewSettings();
          });
        }
      });
    }
  }

    function renderBrewSettings() {
      const state = brewSettingsState.brewSettings;
      const config = state.server || {};
      const available = controller.connected && config.available === true;
      const pending = state.pending;
      const sampleAge = config.sample_age_ms;
      const temperature = config.sensor_temperature_c;
      const activeModel = config.active_thermal_model || {};
      const storedModel = config.temperature_learning &&
        config.temperature_learning.thermal_model || {};
      byId("brew-runtime-control").textContent = !config.available ? "Unavailable" :
        config.brew_override_active ? "Active" :
          config.enabled ? "Enabled" : "Disabled";
      byId("brew-runtime-control").title = config.reason || "";
      byId("steam-runtime-control").textContent = !config.available ? "Unavailable" :
        config.steam_override_active ? "Active" :
          config.steam_enabled ? "Enabled" : "Disabled";
      const preheatReason = config.reason || "";
      const preheatStage = preheatReason === "preheat_warmup_heating" ? "Heating" :
        preheatReason === "preheat_warmup_coasting" ? "Coasting" :
          preheatReason === "preheat_controlling" ? "PID hold" : "Active";
      byId("preheat-runtime-control").textContent = !config.available ? "Unavailable" :
        config.preheat_override_active ? preheatStage :
          config.preheat_enabled ? "Enabled" : "Disabled";
      byId("brew-control-phase").textContent = config.phase || "—";
      byId("brew-control-reason").textContent = config.reason || "Waiting for controller";
      byId("brew-heater-demand").textContent = Number.isFinite(config.heater_demand) ?
        (config.heater_demand * 100).toFixed(0) + "%" : "—";
      byId("brew-active-model").textContent =
        Number.isFinite(activeModel.heater_gain_c_s) &&
        Number.isFinite(activeModel.heater_delay_ms) ?
          (activeModel.source || "unavailable") + " · " +
          activeModel.heater_gain_c_s.toFixed(3) + " °C/s · " +
          activeModel.heater_delay_ms.toFixed(0) + " ms" : "—";
      byId("brew-model-horizon").textContent =
        (activeModel.loading === true ? "Loading" : "Ready") + " · " +
        (activeModel.horizon_latched === true ? "horizon latched" :
          "horizon pending");
      const fitReason = storedModel.fit_reason || "not_fitted";
      const fitShot = storedModel.fit_shot_id ?
        " · " + storedModel.fit_shot_id : "";
      byId("brew-model-fit").textContent = fitReason +
        (Number.isFinite(storedModel.fit_sample_count) ?
          " · " + storedModel.fit_sample_count + " samples" : "") + fitShot;
      byId("brew-boiler-reading").textContent = Number.isFinite(temperature) &&
        Number.isFinite(sampleAge) && sampleAge <= 500 ? temperature.toFixed(1) + " °C" :
        "Waiting for fresh data";
      byId("brew-boiler-target").textContent = Number.isFinite(config.boiler_target_temperature_c) ?
        config.boiler_target_temperature_c.toFixed(1) + " °C" : "—";
      const steamTarget = Number.isFinite(config.steam_target_temperature_c) ?
        config.steam_target_temperature_c : config.settings &&
          config.settings.steam_target_c;
      byId("brew-steam-target").textContent = Number.isFinite(steamTarget) ?
        steamTarget.toFixed(1) + " °C raw" : "—";
      byId("brew-preheat-target").textContent =
        Number.isFinite(config.preheat_target_temperature_c) ?
          config.preheat_target_temperature_c.toFixed(1) + " °C raw" : "— °C raw";
      byId("brew-preheat-demand").textContent =
        Number.isFinite(config.preheat_pid_demand) ?
          (config.preheat_pid_demand * 100).toFixed(0) + "%" : "— %";
      const brewReference = config.brew_reference_temperature_c;
      byId("brew-brew-reference").textContent = Number.isFinite(brewReference) ?
        brewReference.toFixed(1) + " °C" : "—";
      const flow = Number.isFinite(config.estimated_flow_ml_s) ? config.estimated_flow_ml_s : 0;
      const nominalFlow = config.settings && config.settings.flow_ml_s;
      byId("brew-flow-estimate").textContent = Number.isFinite(nominalFlow) ?
        flow.toFixed(1) + " current · " + nominalFlow.toFixed(1) + " nominal ml/s" : "—";
      byId("brew-enabled").checked = state.enabledDraft === true;
      byId("brew-steam-enabled").checked =
        state.steamEnabledDraft === true;
      byId("brew-preheat-enabled").checked =
        state.preheatEnabledDraft === true;
      for (const field of BREW_SETTING_FIELDS) {
        const input = brewSettingInputs.get(field.key);
        if (!state.dirty && !state.pending && state.draft &&
            Number.isFinite(state.draft[field.key])) {
          if (input.type === "checkbox") input.checked = state.draft[field.key] === 1;
          else if (input.type === "time") {
            const minutes = state.draft[field.key];
            input.value = String(Math.floor(minutes / 60)).padStart(2, "0") + ":" +
              String(minutes % 60).padStart(2, "0");
          }
          else if (field.key === "preheat_kp")
            input.value = state.draft[field.key].toFixed(3);
          else if (field.key === "preheat_ki")
            input.value = state.draft[field.key].toFixed(6);
          else input.value = String(state.draft[field.key]);
        }
        input.disabled = !available || Boolean(pending);
      }
      byId("brew-enabled").disabled = !available;
      byId("brew-steam-enabled").disabled = !available;
      byId("brew-preheat-enabled").disabled = !available;
      byId("brew-settings-save").disabled = !available || !state.dirty ||
        Boolean(pending) || state.conflict;
      byId("sound-settings-save").disabled = byId("brew-settings-save").disabled;
      byId("display-sleep-save").disabled = byId("brew-settings-save").disabled;
      byId("display-sleep-schedule").disabled ||= !byId("display-idle-sleep").checked;
      const showSchedule = byId("display-idle-sleep").checked && byId("display-sleep-schedule").checked;
      byId("display-sleep-start").disabled ||= !showSchedule;
      byId("display-sleep-end").disabled ||= !showSchedule;
      const volumePercent = Math.round(Number(byId("sound-volume").value) * 100 / 255);
      byId("sound-volume-value").textContent = volumePercent + "%";
      setAttributeIfChanged(byId("sound-volume"), "aria-valuetext", volumePercent + " percent");
      byId("brew-settings-retry").hidden = !(pending && pending.uncertain);
      byId("brew-settings-retry").disabled = !controller.connected;
      byId("brew-settings-reload").hidden = !state.dirty || Boolean(pending);
      byId("brew-settings-reload").disabled = !available || Boolean(pending);
      byId("display-sleep-retry").hidden = byId("brew-settings-retry").hidden;
      byId("display-sleep-retry").disabled = byId("brew-settings-retry").disabled;
      byId("display-sleep-reload").hidden = byId("brew-settings-reload").hidden;
      byId("display-sleep-reload").disabled = byId("brew-settings-reload").disabled;
      const message = pending ?
        pending.uncertain ? "Outcome unknown. Retry sends the identical request id and values." :
          "Saving settings · job " + (pending.configJobId || "queued") :
        state.conflict ? "Saved settings changed in another session; reload before editing." :
        state.message || (available ? "Settings are synchronized." :
          "Connect to load settings.");
      byId("brew-settings-status").textContent = message + (state.refreshError ?
        " · Status refresh failed: " + state.refreshError : "");
      byId("sound-settings-status").textContent = byId("brew-settings-status").textContent;
      byId("display-sleep-status").textContent = byId("brew-settings-status").textContent;
    }

    async function refreshBrewSettings(snapshot) {
      const response = snapshot ? {value: snapshot} : await api("/v1/config");
      const state = brewSettingsState.brewSettings;
      state.refreshError = null;
      mergeBrewTemperatureConfig(state, response.value);
      const pending = state.pending;
      if (pending && pending.configJobId !== null) {
        const result = await api("/v1/config/jobs/" + pending.configJobId);
        const job = result.value;
        if (job.state === "completed") {
          state.pending = null;
          state.dirty = false;
          state.rawDraft = {};
          state.message = job.target_mirror_error ?
            "Settings saved; target mirror failed: " + job.target_mirror_error :
            "Settings saved · revision " + job.revision;
          mergeBrewTemperatureConfig(state, response.value);
        } else if (job.state === "failed") {
          state.pending = null;
          state.dirty = true;
          state.message = job.error || "Settings were not saved.";
        } else if (job.state === "unknown") {
          pending.uncertain = true;
          pending.configJobId = null;
          state.message = "Settings receipt is unavailable; retry the same request to reconcile.";
        }
      }
      renderBrewSettings();
      return response.value;
    }

    async function submitBrewSettings(event) {
      if (event) event.preventDefault();
      const state = brewSettingsState.brewSettings;
      if (!controller.connected || state.conflict ||
          (state.pending && !state.pending.uncertain)) return;
      try {
        if (!state.pending) {
          const draft = {};
          for (const field of BREW_SETTING_FIELDS) {
            const input = brewSettingInputs.get(field.key);
            const raw = input.type === "time" && input.disabled && !input.value ?
              String(state.draft[field.key]) : brewInputValue(input);
            const value = Number(raw);
            if (!/^[+-]?(?:\d+(?:\.\d+)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(raw) ||
                !Number.isFinite(value) ||
                field.integer && !Number.isInteger(value) ||
                value < field.min || value > field.max) {
              throw new Error(field.label + " is outside its valid range.");
            }
            draft[field.key] = value;
          }
          if (draft.display_idle_sleep && draft.display_sleep_schedule &&
              draft.display_sleep_start_minute === draft.display_sleep_end_minute) {
            throw new Error("Display sleep start and end must differ.");
          }
          state.draft = draft;
          state.rawDraft = {};
          state.enabledDraft = byId("brew-enabled").checked;
          state.steamEnabledDraft =
            byId("brew-steam-enabled").checked;
          state.preheatEnabledDraft =
            byId("brew-preheat-enabled").checked;
        }
        const requestId = "web-" + Date.now().toString(36) + "-" +
          Math.random().toString(36).slice(2, 12);
        const payload = prepareBrewTemperatureRequest(state, requestId);
        renderBrewSettings();
        const result = await api("/v1/config", {method: "PUT",
          body: JSON.stringify({settings: payload.settings,
            runtime_id: payload.runtime_id,
            expected_revision: payload.expected_revision,
            request_id: payload.request_id,
            enabled: payload.enabled,
            steam_enabled: payload.steam_enabled,
            preheat_enabled: payload.preheat_enabled})});
        const receipt = result.value;
        if (receipt.config_job_id !== null && receipt.config_job_id !== undefined) {
          state.pending.configJobId = receipt.config_job_id;
          state.pending.uncertain = false;
          state.message = "Saving settings…";
        } else {
          state.pending = null;
          state.dirty = false;
          state.rawDraft = {};
          state.message = "Settings accepted · revision " + receipt.revision;
          mergeBrewTemperatureConfig(state, {...state.server,
            revision: receipt.revision, enabled: receipt.enabled,
            steam_enabled: receipt.steam_enabled === undefined ?
              state.server.steam_enabled : receipt.steam_enabled,
            preheat_enabled: receipt.preheat_enabled === undefined ?
              state.server.preheat_enabled : receipt.preheat_enabled});
        }
        try { await refreshBrewSettings(); }
        catch (error) {
          state.refreshError = error.message;
          renderBrewSettings();
        }
      } catch (error) {
        if (error.status >= 400 && error.status < 500) {
          state.pending = null;
          state.dirty = true;
          state.message = error.message;
          try { await refreshBrewSettings(); } catch (_) { renderBrewSettings(); }
          state.message = error.message;
        } else if (state.pending) {
          state.pending.uncertain = true;
          state.message = "Outcome unknown: " + error.message;
        } else {
          state.message = error.message;
        }
        renderBrewSettings();
      }
    }

    function reloadBrewSettingsDraft() {
      const state = brewSettingsState.brewSettings;
      if (state.pending || !state.server) return;
      state.dirty = false;
      state.rawDraft = {};
      state.message = "Reloaded saved settings · revision " + state.server.revision;
      mergeBrewTemperatureConfig(state, state.server);
      renderBrewSettings();
    }

    async function disableBrewRuntime(state) {
      if (!controller.connected) {
        throw new Error("Current controller settings are unavailable.");
      }
      const latest = await api("/v1/config");
      mergeBrewTemperatureConfig(state, latest.value);
      const current = latest.value;
      if (!current || typeof current.runtime_id !== "string" ||
          !Number.isInteger(current.revision)) {
        throw new Error("Current controller settings are unavailable.");
      }
      const requestId = "web-off-" + Date.now().toString(36) + "-" +
        Math.random().toString(36).slice(2, 12);
      await api("/v1/config", {method: "PUT",
        body: JSON.stringify({settings: {}, runtime_id: current.runtime_id,
          expected_revision: current.revision, request_id: requestId,
          enabled: false})});
      state.enabledDraft = false;
      state.message = "Brew override disabled. Save to keep other changes.";
      state.server = {...state.server, enabled: false};
      try { await refreshBrewSettings(); }
      catch (error) {
        state.refreshError = error.message;
        renderBrewSettings();
      }
    }

    async function disableSteamRuntime(state) {
      if (!controller.connected) {
        throw new Error("Current controller settings are unavailable.");
      }
      const latest = await api("/v1/config");
      mergeBrewTemperatureConfig(state, latest.value);
      const current = latest.value;
      if (!current || typeof current.runtime_id !== "string" ||
          !Number.isInteger(current.revision)) {
        throw new Error("Current controller settings are unavailable.");
      }
      const requestId = "web-steam-off-" + Date.now().toString(36) + "-" +
        Math.random().toString(36).slice(2, 12);
      await api("/v1/config", {method: "PUT",
        body: JSON.stringify({settings: {}, runtime_id: current.runtime_id,
          expected_revision: current.revision, request_id: requestId,
          steam_enabled: false})});
      state.steamEnabledDraft = false;
      state.message = "Steam override disabled. Save to keep other changes.";
      state.server = {...state.server, steam_enabled: false};
      try { await refreshBrewSettings(); }
      catch (error) {
        state.refreshError = error.message;
        renderBrewSettings();
      }
    }

    async function disablePreheatRuntime(state) {
      if (!controller.connected) {
        throw new Error("Current controller settings are unavailable.");
      }
      const latest = await api("/v1/config");
      mergeBrewTemperatureConfig(state, latest.value);
      const current = latest.value;
      if (!current || typeof current.runtime_id !== "string" ||
          !Number.isInteger(current.revision)) {
        throw new Error("Current controller settings are unavailable.");
      }
      const requestId = "web-preheat-off-" + Date.now().toString(36) + "-" +
        Math.random().toString(36).slice(2, 12);
      await api("/v1/config", {method: "PUT",
        body: JSON.stringify({settings: {}, runtime_id: current.runtime_id,
          expected_revision: current.revision, request_id: requestId,
          preheat_enabled: false})});
      state.preheatEnabledDraft = false;
      state.message = "Preheat override disabled. Save to keep other changes.";
      state.server = {...state.server, preheat_enabled: false};
      try { await refreshBrewSettings(); }
      catch (error) {
        state.refreshError = error.message;
        renderBrewSettings();
      }
    }

  bindBrewFormControls();
  return {renderBrewSettings, refreshBrewSettings, submitBrewSettings,
    reloadBrewSettingsDraft, disableBrewRuntime, disableSteamRuntime,
    disablePreheatRuntime,
    setMessage(message) { brewSettingsState.brewSettings.message = message; },
    setRefreshError(message) {
      brewSettingsState.brewSettings.refreshError = message;
    }};
}
