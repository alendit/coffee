import {importRecipe} from "./recipe-import.js";
import {createRecipePresentation, recipeType} from "./recipe-presentation.js";

const pageSize = 8;
const simpleFields = [
  ["recipe-name", "name"], ["recipe-kind", "coffee_kind"], ["recipe-beans", "coffee_beans"],
  ["recipe-dose", "coffee_weight_g", 0.001, 100],
  ["recipe-grind-number", "grind_number", 1, 31],
  ["recipe-grind-letter", "grind_letter"], ["recipe-target-time", "target_time_s", 0.001, 600],
  ["recipe-target-output", "target_output_g", 0.001, 2000],
  ["recipe-target-temperature", "target_temperature_c", 0, 150],
  ["recipe-pump-strength", "pump_strength_percent", 0, 100],
  ["recipe-preinfusion-enabled", "preinfusion_enabled", "checkbox"],
  ["recipe-preinfusion-start-percent", "preinfusion_start_percent", 1, 100],
  ["recipe-preinfusion-target-pressure", "preinfusion_target_pressure_mbar", 100, 11000, 1000],
  ["recipe-bloom-duration", "bloom_duration_s", 0.1, 30],
  ["recipe-pressurized-bloom-duration", "pressurized_bloom_duration_s", 0, 30],
];
const integral = new Set(["grind_number", "pump_strength_percent",
  "preinfusion_start_percent", "preinfusion_target_pressure_mbar"]);
const simpleDefaults = {coffee_kind: "espresso", grind_number: 9, grind_letter: "E",
  target_time_s: 28, target_output_g: 36, target_temperature_c: 94,
  pump_strength_percent: 100, preinfusion_enabled: false,
  preinfusion_start_percent: 30, preinfusion_target_pressure_mbar: 3000,
  bloom_duration_s: 5, pressurized_bloom_duration_s: 0};

function sameRevision(a, b) {
  return !!a && !!b && a.id === b.id && a.revision === b.revision;
}

function sameValue(a, b) {
  if (a === b || a === null && b === undefined) return true;
  if (typeof a === "number") return Number.isFinite(b) && Math.abs(a - b) < 0.0001;
  return !!a && !!b && typeof a === "object" && typeof b === "object" &&
    Object.keys(a).length === Object.keys(b).length &&
    Object.keys(a).every(key => sameValue(a[key], b[key]));
}

function newId(name) {
  const stem = name.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-|-$/g, "").slice(0, 15) || "profile";
  return stem + "-" + Date.now().toString(36) + "-" + Math.random().toString(36).slice(2, 8);
}

export function createRecipeLibrary({api, byId, controller, delay, document, sendTaskAction}) {
  const presentation = createRecipePresentation(document);
  const {node, button} = presentation;
  const state = {screen: "reader", offset: 0, page: null, loading: false,
    loadingRuntime: null, selected: null, detail: null, readSequence: 0,
    runtimeId: null, pageRuntime: null,
    draft: null, openStages: new Set(), importing: false, pending: null, saving: false,
    selecting: false, importSequence: 0, timeCountError: ""};
  const screenIds = {reader: "recipe-reader", new: "recipe-new-view", import: "recipe-import-view",
    stages: "recipe-stage-editor", simple: "task-recipe-editor"};
  const message = text => { byId("recipe-action-status").textContent = text || ""; };
  const runtime = () => controller.connected ? controller.state?.runtime_id : null;
  const connectionUrl = () => controller.connection ? controller.connection.url : null;
  let pageLoadSequence = 0, entrySequence = 0;

  function isCurrentRuntimeRead(runtimeId, sequence = entrySequence) {
    return runtime() === runtimeId && state.runtimeId === runtimeId &&
      entrySequence === sequence;
  }

  function draftUnavailableMessage() {
    if (!state.draft) return "";
    if (state.draft.connectionUrl !== connectionUrl())
      return "The selected controller changed. Return to the original controller to save this draft.";
    if (state.pending && state.pending.body.runtime_id !== runtime())
      return "This submitted save belongs to the previous controller runtime. Cancel and reopen it before saving here.";
    return "";
  }

  function timeCountReferenceError(profile = state.draft?.recipe?.profile) {
    const stages = profile?.definition?.stages;
    if (!Array.isArray(stages)) return "";
    for (const [index, stage] of stages.entries()) {
      const pump = stage?.pump;
      if (!pump || typeof pump !== "object" || Array.isArray(pump)) continue;
      const hasReferences = Object.prototype.hasOwnProperty.call(pump, "count_time_from");
      if (pump.target !== "time") {
        if (hasReferences) return "Count time references only apply to Time priority stages.";
        continue;
      }
      if (!hasReferences) continue;
      if (!Array.isArray(pump.count_time_from))
        return "Count time references must be a list of preceding stages.";
      const seen = new Set();
      for (const reference of pump.count_time_from) {
        if (!Number.isInteger(reference) || reference < 0 || reference >= index ||
            seen.has(reference))
          return "Count time references must name unique stages before the Time priority stage.";
        seen.add(reference);
      }
    }
    return "";
  }

  function setScreen(screen) {
    state.screen = screen;
    for (const [name, id] of Object.entries(screenIds)) byId(id).hidden = name !== screen;
    message("");
    renderLibrary();
    renderAvailability();
  }

  function renderAvailability() {
    const connected = Boolean(runtime());
    const editing = state.screen === "simple" || state.screen === "stages";
    const unavailable = editing ? draftUnavailableMessage() : "";
    if (unavailable) message(unavailable);
    else if (state.draftUnavailableMessage) message("");
    state.draftUnavailableMessage = unavailable;
    const readOnly = editing && !!unavailable;
    byId("recipe-editor-status").textContent = connected ? "" : "Connect to load recipes.";
    byId("recipe-import").disabled = editing || state.saving;
    byId("recipe-new").disabled = editing || state.saving;
    byId("recipe-clone").disabled = !connected || state.runtimeId !== runtime() ||
      state.screen !== "reader" || !state.detail || state.detail.is_unspecified ||
      byId("recipe-reader-actions").hidden || state.saving;
    const picker = byId("recipe-library-picker");
    picker.disabled = !connected || editing || !picker.children.length;
    byId("recipe-previous-page").disabled = !connected || state.loading || editing || state.offset === 0;
    byId("recipe-next-page").disabled = !connected || state.loading || editing || state.page?.eof !== false;
    byId("recipe-use").disabled = !connected || state.selecting;
    byId("recipe-save").disabled = !connected || readOnly || state.saving;
    const stageSave = byId("recipe-stage-editor").querySelector?.("#recipe-stage-save");
    if (stageSave) stageSave.disabled = !connected || readOnly || state.saving ||
      !!state.timeCountError;
  }

  function renderLibrary() {
    const items = (state.page?.items || []).filter(item => !item.is_unspecified);
    const shown = items.map(item => [item, sameRevision(item, state.selected)]);
    const pickerItems = state.detail && !state.detail.is_unspecified &&
      !items.some(item => sameRevision(item, state.detail)) ? [state.detail, ...items] : items;
    const choices = pickerItems.map(item => {
      const option = node("option", item.name);
      option.value = item.id + ":" + item.revision;
      return option;
    });
    const editing = state.screen === "simple" || state.screen === "stages";
    const entries = [];
    for (const [item, active] of shown) {
      const row = button("", () => open(item), "recipe-entry");
      row.id = "recipe-library-" + item.id;
      row.disabled = editing;
      row.setAttribute("aria-current", String(sameRevision(state.detail, item)));
      row.append(node("strong", item.name), node("small",
        recipeType(item) + (active ? " · Next shot" : "")));
      entries.push(row);
    }
    if (!items.length && !state.loading && state.page) entries.push(node("p", "No recipes on this page.", "muted"));
    byId("recipe-library-entries").replaceChildren(...entries);
    const picker = byId("recipe-library-picker");
    picker.replaceChildren(...choices);
    picker.value = state.detail ? state.detail.id + ":" + state.detail.revision : "";
    byId("recipe-library-pages").hidden = !state.page || state.offset === 0 && state.page.eof === true;
    byId("recipe-selection").textContent = state.selected ? "Next shot · " + state.selected.name +
      (state.selected.revision ? " · v" + state.selected.revision : "") : "";
  }

  function renderReader(detail) {
    const panel = byId("recipe-reader-content");
    panel.replaceChildren(detail ? presentation.review(detail) :
      node("p", state.loading ? "Loading recipes…" : "Open a recipe from the library.", "muted"));
    byId("recipe-reader-actions").hidden = !detail;
    byId("recipe-edit").hidden = !detail || detail.is_unspecified;
    byId("recipe-use").hidden = !detail || detail.is_unspecified || detail.profile_kind === "draft" ||
      sameRevision(detail, state.selected);
  }

  async function read(path, runtimeId) {
    if (runtime() !== runtimeId) throw new Error("The controller changed. Reopen Recipes.");
    const result = await api(path + (path.includes("?") ? "&" : "?") +
      "runtime_id=" + encodeURIComponent(runtimeId));
    if (runtime() !== runtimeId) throw new Error("The controller changed. Reopen Recipes.");
    return result.value;
  }

  async function waitRecipeJob(id, runtimeId, effective = false) {
    if (!Number.isInteger(id) || id <= 0) throw new Error("Controller did not return a recipe job.");
    for (let attempt = 0; attempt < 100; attempt++) {
      const job = await read("/v1/recipes/jobs/" + id + (effective ? "?effective=1" : ""), runtimeId);
      if (job.state === "completed") return job.value;
      if (job.state === "failed") {
        const error = new Error(typeof job.error === "string" ? job.error :
          job.error?.message || "Recipe request failed.");
        error.completed = true;
        throw error;
      }
      await delay(50);
    }
    throw new Error("Recipe request is still pending.");
  }

  async function recipeDetail(id, revision, runtimeId) {
    const receipt = await read("/v1/recipes?recipe_id=" + encodeURIComponent(id) +
      "&revision=" + revision, runtimeId);
    return waitRecipeJob(receipt.job_id, runtimeId, true);
  }

  async function readSelection(runtimeId, sequence = entrySequence) {
    const result = await read("/v1/recipes?selected=1", runtimeId);
    if (!isCurrentRuntimeRead(runtimeId, sequence)) return null;
    state.selected = result.recipe;
    return result.recipe;
  }

  async function loadPage(offset = 0, runtimeId = runtime(), sequence = entrySequence) {
    if (!runtimeId || state.loading && state.loadingRuntime === runtimeId) return;
    const loadId = ++pageLoadSequence;
    const isCurrentPage = () => loadId === pageLoadSequence &&
      isCurrentRuntimeRead(runtimeId, sequence);
    state.loading = true;
    state.loadingRuntime = runtimeId;
    renderAvailability();
    try {
      const receipt = await read("/v1/recipes?offset=" + offset + "&limit=" + pageSize, runtimeId);
      if (!isCurrentPage()) return;
      const page = await waitRecipeJob(receipt.job_id, runtimeId);
      if (!isCurrentPage()) return;
      state.page = page;
      state.offset = offset;
      state.pageRuntime = runtimeId;
    } catch (error) {
      if (isCurrentPage()) message(error.message);
    } finally {
      if (loadId === pageLoadSequence) {
        state.loading = false;
        state.loadingRuntime = null;
        renderLibrary();
        renderAvailability();
      }
    }
  }

  async function open(item) {
    if (!item || !runtime() || state.saving || state.draft) return;
    const sequence = ++state.readSequence;
    byId("recipe-reader-content").replaceChildren(node("p", "Opening " + item.name + "…", "muted"));
    byId("recipe-reader-actions").hidden = true;
    setScreen("reader");
    try {
      const detail = await recipeDetail(item.id, item.revision, runtime());
      if (sequence !== state.readSequence) return;
      if (!sameRevision(detail, item)) throw new Error("The controller returned a different recipe revision.");
      state.detail = detail;
      renderReader(detail);
      renderLibrary();
    } catch (error) {
      if (sequence !== state.readSequence) return;
      renderReader(state.detail);
      message(error.message);
    } finally {
      if (sequence === state.readSequence) renderAvailability();
    }
  }

  async function enter() {
    const runtimeId = runtime();
    if (!runtimeId || state.runtimeId === runtimeId && state.loading &&
        state.loadingRuntime === runtimeId) return;
    const sequence = ++entrySequence;
    if (state.runtimeId !== runtimeId) {
      state.runtimeId = runtimeId;
      state.page = null;
      state.selected = null;
      state.detail = null;
      ++state.readSequence;
      if (state.screen === "reader") renderReader(null);
    }
    await loadPage(state.pageRuntime === runtimeId ? state.offset : 0,
      runtimeId, sequence);
    if (!isCurrentRuntimeRead(runtimeId, sequence)) return;
    try { await readSelection(runtimeId, sequence); }
    catch (error) {
      if (isCurrentRuntimeRead(runtimeId, sequence)) message(error.message);
      return;
    }
    if (!isCurrentRuntimeRead(runtimeId, sequence)) return;
    renderLibrary();
    if (state.screen === "reader" && !state.detail && !state.draft) {
      const first = state.selected && !state.selected.is_unspecified ? state.selected :
        state.page?.items?.find(item => !item.is_unspecified);
      if (first) await open(first); else renderReader(null);
    }
  }

  function observeTask(task) {
    renderAvailability();
    if (byId("recipes-view").hidden || !runtime()) return;
    if (state.runtimeId !== runtime()) enter().catch(() => {});
    if (task?.view === "ready" && task.recipe?.id &&
        !sameRevision(task.recipe, state.selected)) {
      state.selected = task.recipe;
      renderLibrary();
      byId("recipe-use").hidden = !state.detail || state.detail.is_unspecified ||
        state.detail.profile_kind === "draft" || sameRevision(state.detail, state.selected);
    }
  }

  function fillSimple(recipe) {
    const values = {...simpleDefaults, ...recipe};
    for (const [id, key, kind, _maximum, scale] of simpleFields) {
      const input = byId(id);
      const value = values[key];
      if (kind === "checkbox") input.checked = value === true;
      else input.value = value === null || value === undefined ? "" : String(scale ? value / scale : value);
    }
    byId("recipe-simple-title").textContent = recipe.revision ? "Edit Victoria recipe" : "New Victoria recipe";
    syncPreinfusion();
  }

  function syncPreinfusion() {
    const enabled = byId("recipe-preinfusion-enabled").checked;
    byId("recipe-preinfusion-controls").hidden = !enabled;
    for (const id of ["recipe-preinfusion-start-percent", "recipe-preinfusion-target-pressure",
      "recipe-bloom-duration", "recipe-pressurized-bloom-duration"])
      byId(id).disabled = !enabled;
  }

  function simpleValues() {
    const values = {};
    for (const [id, key, min, max, scale] of simpleFields) {
      const input = byId(id);
      const source = input.value;
      let value = min === "checkbox" ? input.checked :
        typeof min === "number" ? Number(source) * (scale || 1) : source.trim();
      if (scale) value = Math.round(value);
      if (typeof min === "number" && (!source || !Number.isFinite(value) ||
          value < min || value > max || integral.has(key) && !Number.isInteger(value))) {
        throw new Error("Check " + key.replace(/_/g, " ") + ".");
      }
      if (typeof value === "string" && !value) throw new Error("Complete the recipe fields.");
      values[key] = value;
    }
    return values;
  }

  function beginDraft(recipe, importing = false) {
    ++state.readSequence;
    state.draft = {connectionUrl: connectionUrl(),
      recipe: JSON.parse(JSON.stringify(recipe))};
    state.timeCountError = timeCountReferenceError(state.draft.recipe.profile);
    state.importing = importing;
    state.pending = null;
    state.openStages = new Set();
    if (recipe.profile) {
      setScreen("stages");
      renderStages();
    } else {
      setScreen("simple");
      fillSimple(recipe);
    }
  }

  function cancel() {
    if (state.saving) return;
    ++state.importSequence;
    state.draft = null;
    state.timeCountError = "";
    state.pending = null;
    setScreen("reader");
    renderReader(state.detail);
  }

  function moveStage(index, destination) {
    const profile = state.draft.recipe.profile;
    const {stages, finish} = profile.definition;
    const order = stages.map((_, i) => i);
    const [stage] = stages.splice(index, 1);
    order.splice(index, 1);
    if (destination !== null) {
      stages.splice(destination, 0, stage);
      order.splice(destination, 0, index);
    }
    for (const rule of [...finish, ...stages.flatMap(item => item.exits)]) {
      if (rule.axis === "water_from_stage" && rule.from_stage !== null) {
        const next = order.indexOf(rule.from_stage);
        rule.from_stage = next < 0 ? null : next;
      }
    }
    for (const stage of stages) {
      const references = stage.pump?.count_time_from;
      if (!Array.isArray(references)) continue;
      stage.pump.count_time_from = references.map(reference => {
        if (reference === null) return null;
        const next = order.indexOf(reference);
        return next < 0 ? null : next;
      });
    }
    for (const adaptation of profile.adaptations || []) {
      if (adaptation.stage === undefined) continue;
      const next = order.indexOf(adaptation.stage);
      if (next < 0) delete adaptation.stage; else adaptation.stage = next;
    }
    state.openStages = new Set(order.flatMap((old, next) => state.openStages.has(old) ? [next] : []));
    renderStages();
  }

  function renderStages(focusCountTime = null) {
    state.timeCountError = timeCountReferenceError();
    const editor = byId("recipe-stage-editor");
    editor.replaceChildren(...presentation.stageEditor(state.draft.recipe, {
      importing: state.importing, cancel, move: moveStage, save, render: renderStages,
      disabled: !runtime() || state.saving || !!draftUnavailableMessage() ||
        !!state.timeCountError,
    }, state.openStages));
    if (focusCountTime) {
      const targetIndex = state.draft.recipe.profile.definition.stages.indexOf(
        focusCountTime.targetStage);
      const candidates = editor.querySelectorAll?.("input[data-count-time-stage]") || [];
      const input = [...candidates].find(element =>
        element.dataset.countTimeTargetStage === String(targetIndex) &&
        element.dataset.countTimeStage === String(focusCountTime.sourceIndex));
      input?.focus();
    }
    if (state.pending) {
      const saveButton = editor.querySelector?.("#recipe-stage-save");
      if (saveButton) saveButton.textContent = "Check save";
    }
  }

  async function importSource(text, filename = "") {
    try {
      const imported = importRecipe(text, filename);
      if (state.page?.items?.some(item => item.name === imported.name) ||
          state.selected?.name === imported.name) imported.name += " copy";
      beginDraft(imported, true);
    } catch (error) {
      byId("recipe-import-status").textContent = error.message;
    }
  }

  async function importFile(file) {
    if (!file) return;
    const sequence = ++state.importSequence;
    try {
      const text = await file.text();
      if (sequence !== state.importSequence || state.screen !== "import") return;
      byId("recipe-import-text").value = text;
      await importSource(text, file.name);
    } catch (error) { byId("recipe-import-status").textContent = error.message; }
  }

  function payload(existingId = null) {
    const recipe = state.draft.recipe;
    const scopeError = timeCountReferenceError(recipe.profile);
    if (scopeError) throw new Error(scopeError);
    const values = recipe.profile ? {
      name: recipe.name.trim(), profile: recipe.profile,
      ...Object.fromEntries(["coffee_weight_g", "target_output_g", "target_time_s",
        "target_temperature_c"].map(key => [key, recipe[key] ?? null])),
    } : simpleValues();
    if (!values.name) throw new Error("Enter a recipe name.");
    const id = recipe.id || existingId || newId(values.name);
    return JSON.parse(JSON.stringify({runtime_id: runtime(), recipe_id: id,
      action: recipe.revision ? "revise" : "create",
      ...(recipe.revision ? {expected_revision: recipe.revision} : {}), ...values}));
  }

  async function checkSaved(body, attempts) {
    const revision = (body.expected_revision || 0) + 1;
    const fields = Object.keys(body).filter(key =>
      !["runtime_id", "recipe_id", "action", "expected_revision"].includes(key));
    for (let attempt = 0; attempt < attempts; attempt++) {
      let detail;
      try {
        detail = await recipeDetail(body.recipe_id, revision, body.runtime_id);
      } catch {
        if (runtime() !== body.runtime_id) return null;
      }
      if (detail?.id === body.recipe_id && detail.revision === revision) {
        if (fields.every(key => sameValue(body[key], detail[key]))) return detail;
        const error = new Error("Another edit already saved this revision. The draft is still open.");
        error.completed = true;
        throw error;
      }
      await delay(100);
    }
    return null;
  }

  async function inspectPendingSave(pending) {
    const body = pending.body;
    let hasReceipt = pending.jobId !== null;
    if (hasReceipt) {
      try { await waitRecipeJob(pending.jobId, body.runtime_id); }
      catch (error) {
        if (error.code !== "job_lookup_failed")
          return {error, writeFailed: error.completed === true};
        // The job can expire while its recipe revision remains in SQLite.
        hasReceipt = false;
      }
    }
    if (hasReceipt) {
      try {
        return {detail: await recipeDetail(body.recipe_id,
          (body.expected_revision || 0) + 1, body.runtime_id)};
      } catch (error) {
        return {error};
      }
    }
    try { return {detail: await checkSaved(body, 8)}; }
    catch (error) { return {error, writeFailed: error.completed === true}; }
  }

  function renderSaveAction() {
    if (state.screen === "stages") renderStages();
    byId("recipe-save").textContent = state.pending ? "Check save" : "Save recipe";
  }

  async function save(event) {
    event?.preventDefault();
    if (state.saving || !state.draft || !runtime()) return;
    const unavailable = draftUnavailableMessage();
    if (unavailable) {
      message(unavailable);
      return;
    }
    const existing = state.pending;
    let body;
    try { body = existing ? existing.body : payload(); }
    catch (error) { message(error.message); return; }
    state.saving = true;
    message(existing ? "Checking the saved revision…" : "Saving…");
    renderAvailability();
    try {
      if (!existing) {
        state.pending = {body, jobId: null};
        try {
          const receipt = (await api("/v1/recipes", {method: "POST",
            body: JSON.stringify(body)})).value;
          if (Number.isInteger(receipt?.job_id) && receipt.job_id > 0)
            state.pending.jobId = receipt.job_id;
        } catch (error) {
          if (error.status >= 400 && error.status < 500) {
            state.pending = null;
            throw error;
          }
        }
      }
      const inspected = await inspectPendingSave(state.pending);
      if (inspected.writeFailed) {
        state.pending = null;
        throw inspected.error;
      }
      if (inspected.error) {
        message(inspected.error.message + " Check save to inspect the same submission.");
        return;
      }
      const detail = inspected.detail;
      if (!detail) {
        message("Save outcome pending. Check the revision before saving again.");
        return;
      }
      state.pending = null;
      state.detail = detail;
      const saved = (detail.profile_kind === "draft" ? "Draft saved · v" : "Saved · v") + detail.revision;
      let moreEdits = true;
      try { moreEdits = !sameValue(payload(body.recipe_id), body); } catch (_error) {}
      if (moreEdits) {
        Object.assign(state.draft.recipe, {id: detail.id, revision: detail.revision});
        state.importing = false;
        if (state.screen === "simple") byId("recipe-simple-title").textContent = "Edit Victoria recipe";
        message(saved + " · Unsaved edits remain open.");
      } else {
        state.draft = null;
        state.timeCountError = "";
        setScreen("reader");
        renderReader(detail);
        message(saved);
      }
      await loadPage(state.offset);
    } catch (error) {
      message(error.message);
    } finally {
      state.saving = false;
      renderSaveAction();
      renderAvailability();
    }
  }

  async function useForNextShot() {
    const item = state.detail;
    const runtimeId = runtime();
    if (!item || !runtimeId || state.selecting || item.profile_kind === "draft") return;
    state.selecting = true;
    renderAvailability();
    message("Selecting v" + item.revision + "…");
    const sequence = entrySequence;
    try {
      await sendTaskAction("select_recipe", {recipe_id: item.id, revision: item.revision});
      for (let attempt = 0; attempt < 20; attempt++) {
        const selected = await readSelection(runtimeId, sequence);
        if (!isCurrentRuntimeRead(runtimeId, sequence)) return;
        if (sameRevision(item, selected)) {
          renderLibrary();
          byId("recipe-use").hidden = sameRevision(state.detail, item);
          message("Selected for next shot · v" + item.revision);
          return;
        }
        await delay(100);
      }
      message("Selection was not confirmed.");
    } catch (error) { message(error.message); }
    finally { state.selecting = false; renderAvailability(); }
  }

  function startPanel(screen) {
    if (state.saving || state.draft) return;
    ++state.readSequence;
    ++state.importSequence;
    setScreen(screen);
    if (screen === "import") {
      byId("recipe-import-status").textContent = "";
      byId("recipe-import-file").value = "";
    }
  }

  byId("recipe-new").addEventListener("click", () => startPanel("new"));
  byId("recipe-import").addEventListener("click", () => startPanel("import"));
  byId("recipe-clone").addEventListener("click", () => {
    if (byId("recipe-clone").disabled) return;
    const {id, revision, name, ...copy} = state.detail;
    const encoder = new TextEncoder();
    const characters = Array.from(name);
    while (encoder.encode(characters.join("")).length > 59) characters.pop();
    beginDraft({...copy, name: characters.join("").trimEnd() + " copy"});
  });
  byId("recipe-new-victoria").addEventListener("click", () => beginDraft({}));
  byId("recipe-new-stages").addEventListener("click", () => beginDraft({name: "", profile: {
    origin: "manual", notes: "", adaptations: [], draft_reasons: [],
    definition: {version: 1, stages: [presentation.newStage(0)], finish: []},
  }}));
  for (const id of ["recipe-new-cancel", "recipe-import-cancel", "recipe-simple-cancel"]) {
    byId(id).addEventListener("click", cancel);
  }
  byId("recipe-edit").addEventListener("click", () => {
    if (state.detail) beginDraft(state.detail);
  });
  byId("recipe-use").addEventListener("click", useForNextShot);
  byId("recipe-preinfusion-enabled").addEventListener("change", syncPreinfusion);
  byId("task-recipe-form").addEventListener("submit", save);
  byId("recipe-previous-page").addEventListener("click", () => loadPage(Math.max(0, state.offset - pageSize)));
  byId("recipe-next-page").addEventListener("click", () => loadPage(state.page.next_offset));
  byId("recipe-library-picker").addEventListener("change", event => open(
    state.page?.items?.find(item => event.target.value === item.id + ":" + item.revision)));
  byId("recipe-import-review").addEventListener("click", () => importSource(byId("recipe-import-text").value));
  byId("recipe-import-file").addEventListener("change", event => importFile(event.target.files?.[0]));
  const zone = byId("recipe-drop-zone");
  zone.addEventListener("dragover", event => { event.preventDefault(); zone.dataset.over = "true"; });
  zone.addEventListener("dragleave", () => { zone.dataset.over = "false"; });
  zone.addEventListener("drop", event => {
    event.preventDefault();
    zone.dataset.over = "false";
    const file = event.dataTransfer?.files?.[0];
    if (file) return importFile(file);
    const text = event.dataTransfer?.getData("text/plain");
    if (text) { byId("recipe-import-text").value = text; return importSource(text); }
  });
  renderReader(null);
  renderAvailability();
  return {enter, observeTask, recipeDetail: (id, revision) => recipeDetail(id, revision, runtime())};
}
