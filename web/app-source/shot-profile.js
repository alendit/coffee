import {LCC_PUMP_EXIT_SOURCE} from "./config.js";

  function liveTemperatureProfile(live) {
    const configuredTarget = live && Number.isFinite(live.target_temperature_c) ?
      live.target_temperature_c : NaN;
    const reportedEffectiveTarget = live &&
      Number.isFinite(live.effective_target_temperature_c) ?
      live.effective_target_temperature_c : NaN;
    const modeKnown = Boolean(live && live.steam_mode_known === true);
    const steamActive = Boolean(modeKnown &&
      live.steam_mode === true);
    const modeSource = live && typeof live.steam_mode_source === "string" ?
      live.steam_mode_source : "unknown";
    const modeSourceLabel = !modeKnown ? "Mode unknown" :
      steamActive ? (modeSource === "inferred_gicar_0x10_toggle" ?
        "Steam · inferred" : "Steam · assumed") :
      modeSource === "inferred_gicar_0x10_toggle" ? "Brew · inferred" :
      modeSource === LCC_PUMP_EXIT_SOURCE ? "Brew · LCC inferred" :
      "Brew · assumed";
    const modeSourceTitle = modeSource === LCC_PUMP_EXIT_SOURCE ?
      "Brew inferred from the LCC payload B bit 0x10 pump command. Brew is assumed at startup and after signal gaps; a clean steam-button release is required before another entry." :
      modeSource === "inferred_gicar_0x10_toggle" ?
      "Gicar steam-button toggle inference. Brew is assumed at startup and after gaps; a clean release is required before another toggle." :
      modeSource === "assumed_brew_baseline" ?
      "Brew is assumed at controller startup and after signal gaps; a clean release arms the next toggle." :
      "Mode source is unavailable.";
    return {
      configuredTarget: Number.isFinite(configuredTarget) ? configuredTarget : null,
      effectiveTarget: Number.isFinite(reportedEffectiveTarget) ?
        reportedEffectiveTarget : configuredTarget,
      modeKnown,
      steamActive,
      modeSource,
      modeSourceLabel,
      modeSourceTitle,
      targetLabel: !modeKnown ? "Mode unknown · " :
        steamActive ? "Steam target " : "Target ",
    };
  }

  function captureModeDisplay(summary) {
    const source = summary && summary.steam_mode_source;
    const label = source === LCC_PUMP_EXIT_SOURCE ? "Brew · LCC inferred" :
      source === "inferred_gicar_0x10_toggle" ?
      (summary.steam_mode ? "Steam · inferred" : "Brew · inferred") :
      source === "assumed_brew_baseline" ? "Brew · assumed" : "Mode unknown";
    const sourceTitle = source === LCC_PUMP_EXIT_SOURCE ?
      "Brew inferred from the LCC payload B bit 0x10 pump command. " : "";
    return {label, title: sourceTitle + (summary && summary.steam_mode_limitation ?
      summary.steam_mode_limitation : "Initial mode baseline is unavailable.")};
  }

  function cleaningFlushLabel(source) {
    const rawCount = source && source.cleaning_flush_count;
    const count = Number.isInteger(rawCount) && rawCount >= 0 ?
      Math.min(rawCount, 0xffff) : 0;
    return "Flushes " + count +
      (source && source.cleaning_flush_count_uncertain === true ? "+" : "");
  }

  function shotPhases({pumpStart, brewStart, end, finishingStart,
                       preinfusion, preheat = true}) {
    if (!Number.isFinite(end)) return [];
    const phases = [];
    const machineEnd = Number.isFinite(finishingStart) ?
      Math.min(end, finishingStart) : end;
    const add = (label, start, stop, color, background) => {
      if (!Number.isFinite(start) || !Number.isFinite(stop) || start > machineEnd) return;
      phases.push({label, start, end: Math.min(machineEnd, stop), color, background});
    };
    if (preheat) add("Preheat", 0, pumpStart ?? machineEnd,
      "#89613d", "rgba(149,101,54,0.12)");
    if (preinfusion) add("Preinfusion", pumpStart, brewStart ?? machineEnd,
      "#79618f", "rgba(139,111,177,0.12)");
    add("Brewing", brewStart, machineEnd,
      "#426f65", "rgba(74,132,118,0.12)");
    if (Number.isFinite(finishingStart) && finishingStart <= end)
      phases.push({label: "Finishing", start: finishingStart, end,
        color: "#526d87", background: "rgba(91,120,146,0.12)"});
    return phases;
  }

  function phaseLabel(phase) {
    return phase.label + " " + (phase.end - phase.start).toFixed(1) + " s";
  }

export {liveTemperatureProfile, captureModeDisplay, cleaningFlushLabel, shotPhases, phaseLabel};
