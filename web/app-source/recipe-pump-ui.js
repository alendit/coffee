import {PUMP_STRENGTH_DEBOUNCE_MS} from "./config.js";

export function createRecipePumpUi(dependencies) {
  const {api, browserWorkspace, byId, clearTimeout, controller, pollState,
    renderTaskView, setAttributeIfChanged, setIfChanged, setTimeout,
    taskState} = dependencies;
  const pumpState = {pumpStrengthBusy: false, pumpStrengthPending: null,
    pumpStrengthDraft: null, pumpStrengthMessage: "",
    pumpStrengthMessageTarget: null, pumpStrengthDebounced: null,
    pumpStrengthDebounceTimer: null, pumpStrengthInteraction: null,
    pumpStrengthIgnoreInputUntilNewGesture: false, pumpStrengthRebase: null};
    function pumpStrengthScope(task) {
      const pump = task && task.pump_strength;
      const context = pump && pump.action_context;
      if (!context || typeof context !== "object") return null;
      if (context.kind === "shot" && typeof context.shot_id === "string" &&
          context.shot_id.length > 0) {
        return {kind: "shot", key: "shot:" + context.shot_id,
          shotId: context.shot_id, token: {expected_shot_id: context.shot_id,
            expected_idle_generation: null}};
      }
      if (context.kind === "idle" &&
          Number.isInteger(context.idle_generation) && context.idle_generation > 0 &&
          typeof context.recipe_id === "string" && context.recipe_id &&
          Number.isInteger(context.recipe_revision) &&
          context.recipe_revision > 0) {
        return {kind: "idle", key: "idle:" + context.idle_generation,
          generation: context.idle_generation, recipeId: context.recipe_id,
          recipeRevision: context.recipe_revision,
          token: {expected_shot_id: null,
            expected_idle_generation: context.idle_generation}};
      }
      return null;
    }

    function pumpStrengthValue(pump) {
      if (!pump) return null;
      const value = pump.target_percent;
      return Number.isInteger(value) && value >= 0 && value <= 100 ? value : null;
    }

    function pumpStrengthReportedValue(pump) {
      if (!pump) return null;
      const value = pump.reported_percent;
      return Number.isInteger(value) && value >= 0 && value <= 100 ? value : null;
    }

    function pumpStartupCalibrationReady(pump) {
      return pump?.calibration_ready === true;
    }

    function pumpStrengthMessageTarget(scope) {
      return scope?.kind === "shot" ? "shot:" + scope.shotId :
        scope?.kind === "idle" ? "idle:" + scope.recipeId + ":" +
          scope.recipeRevision : null;
    }

    function renderPumpStrength(task) {
      const panel = byId("task-pump-strength-panel");
      const pump = task && task.pump_strength && typeof task.pump_strength === "object" ?
        task.pump_strength : null;
      const scope = pumpStrengthScope(task);
      const interaction = pumpState.pumpStrengthInteraction;
      if (interaction && !interaction.invalid &&
          !samePumpStrengthTarget(interaction.scope, scope)) {
        interaction.invalid = true;
        pumpState.pumpStrengthDraft = null;
        cancelPumpStrengthDebounce();
      }
      const supportedView = task && ["ready", "brew", "result"].includes(task.view);
      if (pumpState.pumpStrengthMessage && pumpState.pumpStrengthMessageTarget &&
          pumpState.pumpStrengthMessageTarget !== pumpStrengthMessageTarget(scope)) {
        pumpState.pumpStrengthMessage = "";
        pumpState.pumpStrengthMessageTarget = null;
      }
      const steamMode = task && task.steam_mode_known === true &&
        task.steam_mode === true && task.timer_state !== "shot" &&
        task.timer_state !== "cleaning";
      setIfChanged(panel, "hidden", !supportedView || steamMode);
      if (!supportedView || steamMode) return;
      const active = scope?.kind === "shot";
      const calibrationReady = pumpStartupCalibrationReady(pump);
      const calibrationNeeded = !active && !calibrationReady;
      setIfChanged(byId("task-pump-strength-scope"), "textContent",
        active ? "This shot" : "Current dimmer");
      const configured = pump?.recipe_percent;
      setIfChanged(byId("task-pump-strength-recipe"), "textContent",
        Number.isInteger(configured) && configured >= 0 && configured <= 100 ?
          "Recipe " + configured + "%" : "Recipe —%");
      const target = pumpStrengthValue(pump, scope);
      const reportedLevel = pumpStrengthReportedValue(pump);
      const slider = byId("task-pump-strength-slider");
      const shown = pumpState.pumpStrengthDraft === null ? target :
        pumpState.pumpStrengthDraft;
      setIfChanged(slider, "value", Number.isInteger(shown) ? String(shown) : "0");
      setIfChanged(byId("task-pump-strength-value"), "textContent",
        Number.isInteger(shown) ? shown + "%" : "Unknown");
      const draftPercent = Number.isInteger(pumpState.pumpStrengthDraft) ?
        pumpState.pumpStrengthDraft : null;
      const requestPercent = draftPercent !== null ? draftPercent :
        Number.isInteger(pump?.requested_percent) ? pump.requested_percent : target;
      const requestKind = draftPercent !== null ||
        active && pump?.manual_override === true ? "Requested" :
        active && pump?.source === "flow" ? "Flow target" :
        active ? "Shot recipe" : pump?.source === "manual" ?
          "Manual idle" : "Idle target";
      const requested = Number.isInteger(requestPercent) ?
        requestKind + " " + requestPercent + "%" : requestKind + " —%";
      const acknowledged = Number.isInteger(pump?.accepted_percent) ?
        "Accepted " + pump.accepted_percent + "%" : "Not yet confirmed";
      const outputStatus = pump?.output_unknown === true ?
        "Output unknown" : acknowledged;
      const reported = Number.isInteger(reportedLevel) ?
        "Last reported " + reportedLevel + "%" : "Last reported unknown";
      const readiness = typeof pump?.readiness === "string" ? pump.readiness : "unavailable";
      const frequency = Number.isInteger(pump?.frequency_hz) ?
        " · " + pump.frequency_hz + " Hz" : "";
      const hasPendingTarget = pump?.pending === true;
      const applying = pump?.output_unknown === true ?
        " · retrying automatically" :
        hasPendingTarget ? " · applying" : "";
      const pumpError = pump?.error === "set_no_ack" ?
        " · Dimmer response timed out" : pump?.error ? " · Dimmer error" : "";
      const pumpDetails = requested + " · " + outputStatus + " · " + reported + " · " +
        (calibrationNeeded ? "calibration needed" : readiness) +
        applying + frequency + pumpError;
      setIfChanged(byId("task-pump-strength-status"), "textContent",
        pumpState.pumpStrengthMessage ? pumpState.pumpStrengthMessage + " · " + pumpDetails :
          pumpDetails);
      setIfChanged(byId("task-pump-strength-status"), "hidden",
        !pumpState.pumpStrengthMessage && readiness === "ready" && !calibrationNeeded &&
        !hasPendingTarget && !pump?.output_unknown && !pump?.error &&
        Number.isInteger(reportedLevel));
      const recoveryRequired = pump?.output_unknown === true;
      const canAct = !!controller.connected && !!scope && !taskState.taskActionBusy &&
        !calibrationNeeded && !recoveryRequired;
      const canRecover = !!controller.connected && !!scope &&
        !taskState.taskActionBusy && recoveryRequired;
      setIfChanged(slider, "disabled", !canAct || target === null);
      setAttributeIfChanged(slider, "aria-valuetext",
        target === null ? "Target unknown" :
          pumpState.pumpStrengthDraft === null ?
            "Target " + target + "%" :
            "Requested " + pumpState.pumpStrengthDraft +
              "%; last reported level " +
              (Number.isInteger(reportedLevel) ? reportedLevel + "%" : "unknown"));
      const useRecipe = byId("task-pump-strength-use-recipe");
      const flowHandoff = active && pump?.source === "flow";
      setIfChanged(useRecipe, "textContent",
        flowHandoff ? "Resume flow" : active ? "Use recipe" : "Reset to 100%");
      const hasOverride = recoveryRequired || (active ?
        pump?.manual_override === true :
        pump?.source === "manual" || target !== 100);
      setIfChanged(useRecipe, "disabled",
        !(canAct || canRecover) || pumpState.pumpStrengthBusy || !hasOverride);
    }

    function samePumpStrengthTarget(expected, current) {
      if (!expected || !current || expected.kind !== current.kind) return false;
      if (expected.kind === "shot") return expected.shotId === current.shotId;
      return expected.recipeId === current.recipeId &&
        expected.recipeRevision === current.recipeRevision &&
        (expected.generation === current.generation ||
         pumpState.pumpStrengthRebase?.recipeId === current.recipeId &&
         pumpState.pumpStrengthRebase?.recipeRevision === current.recipeRevision &&
         pumpState.pumpStrengthRebase?.generation === current.generation);
    }

    function beginPumpStrengthInteraction(kind) {
      const scope = pumpStrengthScope(taskState.taskView);
      cancelPumpStrengthDebounce();
      if (!pumpState.pumpStrengthBusy) pumpState.pumpStrengthRebase = null;
      pumpState.pumpStrengthIgnoreInputUntilNewGesture = false;
      pumpState.pumpStrengthInteraction = {kind, scope, invalid: !scope};
      if (!scope) pumpState.pumpStrengthDraft = null;
      return pumpState.pumpStrengthInteraction;
    }

    function cancelPumpStrengthDebounce() {
      if (pumpState.pumpStrengthDebounceTimer !== null) {
        clearTimeout(pumpState.pumpStrengthDebounceTimer);
      }
      pumpState.pumpStrengthDebounceTimer = null;
      pumpState.pumpStrengthDebounced = null;
    }

    function flushPumpStrengthDebounce() {
      const pending = pumpState.pumpStrengthDebounced;
      if (pumpState.pumpStrengthDebounceTimer !== null) {
        clearTimeout(pumpState.pumpStrengthDebounceTimer);
      }
      pumpState.pumpStrengthDebounceTimer = null;
      pumpState.pumpStrengthDebounced = null;
      if (!pending) return false;
      if (!samePumpStrengthTarget(pending.scope,
          pumpStrengthScope(taskState.taskView))) {
        pumpState.pumpStrengthDraft = null;
        renderPumpStrength(taskState.taskView);
        return false;
      }
      return queuePumpStrength("pump_strength_override", pending.percent,
        pending.scope).catch(() => false);
    }

    function debouncePumpStrength(percent, capturedScope) {
      if (pumpState.pumpStrengthDebounceTimer !== null) {
        clearTimeout(pumpState.pumpStrengthDebounceTimer);
      }
      pumpState.pumpStrengthDebounced = {percent, scope: capturedScope};
      pumpState.pumpStrengthDebounceTimer = setTimeout(() => {
        pumpState.pumpStrengthDebounceTimer = null;
        flushPumpStrengthDebounce();
      }, PUMP_STRENGTH_DEBOUNCE_MS);
      return true;
    }

    function endPumpStrengthInteraction() {
      const interaction = pumpState.pumpStrengthInteraction;
      if (interaction && !samePumpStrengthTarget(interaction.scope,
          pumpStrengthScope(taskState.taskView))) interaction.invalid = true;
      let flushed = false;
      if (interaction?.invalid) cancelPumpStrengthDebounce();
      else flushed = flushPumpStrengthDebounce();
      if (interaction?.invalid) pumpState.pumpStrengthDraft = null;
      pumpState.pumpStrengthInteraction = null;
      if (!pumpState.pumpStrengthBusy && !pumpState.pumpStrengthPending) {
        pumpState.pumpStrengthDraft = null;
        pumpState.pumpStrengthRebase = null;
      }
      renderPumpStrength(taskState.taskView);
      return flushed;
    }

    function queuePumpStrength(action, percent = null, capturedScope = null) {
      const scope = capturedScope || pumpStrengthScope(taskState.taskView);
      if (!controller.connected || !controller.state?.runtime_id || !scope)
        return Promise.resolve(false);
      if (scope.kind === "idle" &&
          !pumpStartupCalibrationReady(taskState.taskView?.pump_strength) &&
          !(action === "pump_strength_reset" &&
            taskState.taskView?.pump_strength?.output_unknown === true))
        return Promise.resolve(false);
      if (!samePumpStrengthTarget(scope, pumpStrengthScope(taskState.taskView)))
        return Promise.resolve(false);
      if (action === "pump_strength_override" &&
          (!Number.isInteger(percent) || percent < 0 || percent > 100))
        return Promise.resolve(false);
      pumpState.pumpStrengthMessage = "";
      pumpState.pumpStrengthMessageTarget = null;
      pumpState.pumpStrengthPending = {action, percent, scope};
      if (!capturedScope && !pumpState.pumpStrengthBusy) pumpState.pumpStrengthRebase = null;
      return drainPumpStrengthQueue();
    }

    async function drainPumpStrengthQueue() {
      if (pumpState.pumpStrengthBusy) return true;
      pumpState.pumpStrengthBusy = true;
      renderTaskView(taskState.taskView);
      try {
        while (pumpState.pumpStrengthPending) {
          const request = pumpState.pumpStrengthPending;
          pumpState.pumpStrengthPending = null;
          const current = pumpStrengthScope(taskState.taskView);
          if (!samePumpStrengthTarget(request.scope, current)) {
            pumpState.pumpStrengthPending = null;
            pumpState.pumpStrengthRebase = null;
            break;
          }
          const token = current.kind === "shot" ?
            {expected_shot_id: current.shotId, expected_idle_generation: null} :
            {expected_shot_id: null, expected_idle_generation: current.generation};
          try {
            const body = {runtime_id: controller.state.runtime_id,
              action: request.action, ...token};
            if (request.action === "pump_strength_override") {
              body.percent = request.percent;
            }
            const response = await api("/v1/task-view/actions", {method: "POST",
              body: JSON.stringify(body)});
            pumpState.pumpStrengthMessage = "";
            pumpState.pumpStrengthMessageTarget = null;
            if (response.value.task_view) {
              taskState.taskView = response.value.task_view;
              controller.state = {...controller.state, task_view: taskState.taskView};
              const updated = pumpStrengthScope(taskState.taskView);
              pumpState.pumpStrengthRebase = updated?.kind === "idle" ? {
                recipeId: updated.recipeId, recipeRevision: updated.recipeRevision,
                generation: updated.generation} : null;
              renderTaskView(taskState.taskView);
              browserWorkspace.publish().catch(() => {});
            }
            await pollState();
          } catch (error) {
            pumpState.pumpStrengthPending = null;
            pumpState.pumpStrengthRebase = null;
            if (pumpState.pumpStrengthInteraction) {
              pumpState.pumpStrengthInteraction.invalid = true;
              pumpState.pumpStrengthDraft = null;
            }
            const failureMessage = error.status >= 400 && error.status < 500 ?
              "Dimmer update rejected · controller state refreshed." :
              "Outcome unknown · not resent.";
            await pollState();
            pumpState.pumpStrengthMessage = failureMessage;
            pumpState.pumpStrengthMessageTarget = pumpStrengthMessageTarget(
              pumpStrengthScope(taskState.taskView));
            break;
          }
        }
      } finally {
        pumpState.pumpStrengthBusy = false;
        if (!pumpState.pumpStrengthInteraction || pumpState.pumpStrengthInteraction.invalid) {
          pumpState.pumpStrengthDraft = null;
        }
        if (!pumpState.pumpStrengthInteraction && !pumpState.pumpStrengthPending) {
          pumpState.pumpStrengthRebase = null;
        }
        renderTaskView(taskState.taskView);
      }
      return true;
    }

    function bindPumpStrengthControls() {
      const slider = byId("task-pump-strength-slider");
      slider.addEventListener("pointerdown", event => {
        beginPumpStrengthInteraction("pointer");
        if (Number.isInteger(event.pointerId) && event.target.setPointerCapture) {
          try { event.target.setPointerCapture(event.pointerId); } catch (_error) {}
        }
      });
      const endPointer = () => {
        if (pumpState.pumpStrengthInteraction?.kind !== "pointer") return;
        const flushed = endPumpStrengthInteraction();
        pumpState.pumpStrengthIgnoreInputUntilNewGesture = true;
        return flushed;
      };
      slider.addEventListener("pointerup", endPointer);
      slider.addEventListener("pointercancel", endPointer);
      slider.addEventListener("lostpointercapture", endPointer);
      slider.addEventListener("keydown", () => {
        if (pumpState.pumpStrengthInteraction?.kind !== "keyboard") {
          beginPumpStrengthInteraction("keyboard");
        }
      });
      slider.addEventListener("keyup", () => {
        if (pumpState.pumpStrengthInteraction?.kind === "keyboard") {
          const flushed = endPumpStrengthInteraction();
          pumpState.pumpStrengthIgnoreInputUntilNewGesture = true;
          return flushed;
        }
      });
      slider.addEventListener("input", event => {
        if (pumpState.pumpStrengthIgnoreInputUntilNewGesture) return;
        if (!pumpState.pumpStrengthInteraction) beginPumpStrengthInteraction("input");
        const interaction = pumpState.pumpStrengthInteraction;
        if (!interaction || interaction.invalid ||
            !samePumpStrengthTarget(interaction.scope,
              pumpStrengthScope(taskState.taskView))) {
          if (interaction) interaction.invalid = true;
          pumpState.pumpStrengthDraft = null;
          renderPumpStrength(taskState.taskView);
          return;
        }
        const percent = Number(event.target.value);
        if (!Number.isInteger(percent) || percent < 0 || percent > 100) return;
        pumpState.pumpStrengthDraft = percent;
        renderPumpStrength(taskState.taskView);
        return debouncePumpStrength(percent, interaction.scope);
      });
      slider.addEventListener("change", () => {
        pumpState.pumpStrengthIgnoreInputUntilNewGesture = false;
        return endPumpStrengthInteraction();
      });
      byId("task-pump-strength-use-recipe").addEventListener("click", () => {
        cancelPumpStrengthDebounce();
        pumpState.pumpStrengthDraft = null;
        return queuePumpStrength("pump_strength_reset").catch(() => {});
      });
    }

    bindPumpStrengthControls();

  return {pumpState, pumpStrengthScope,
    pumpStrengthValue, pumpStrengthReportedValue,
    pumpStartupCalibrationReady, pumpStrengthMessageTarget, renderPumpStrength,
    samePumpStrengthTarget, beginPumpStrengthInteraction,
    cancelPumpStrengthDebounce, flushPumpStrengthDebounce,
    debouncePumpStrength, endPumpStrengthInteraction,
    queuePumpStrength, drainPumpStrengthQueue};
}
