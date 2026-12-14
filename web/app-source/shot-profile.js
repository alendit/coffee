import {LCC_PUMP_EXIT_SOURCE, chartColors} from "./config.js";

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

  // CoreS3 stage order, darkened for a white chart. Heat loading borrows
  // gold without advancing the recipe index.
  const stageColors = ["#008bbd", "#8656cf", "#de643d", "#009977", "#cf518c", "#ce900b"];
  export function stageColor(index) {
    return stageColors[index % stageColors.length];
  }

  function phasePaint(color) {
    return {color, background: color + "1c"};
  }

  function shotPhases({pumpStart, brewStart, end, finishingStart,
                       preinfusion, preheat = true}) {
    if (!Number.isFinite(end)) return [];
    const phases = [];
    const machineEnd = Number.isFinite(finishingStart) ?
      Math.min(end, finishingStart) : end;
    const add = (label, start, stop, color, outside = false) => {
      if (!Number.isFinite(start) || !Number.isFinite(stop) || start > machineEnd) return;
      phases.push({label, start, end: Math.min(machineEnd, stop), ...phasePaint(color), outside});
    };
    if (preheat) add("Preheat", 0, pumpStart ?? machineEnd, stageColors.at(-1), true);
    if (preinfusion) add("Preinfusion", pumpStart, brewStart ?? machineEnd, stageColor(0));
    add("Brewing", brewStart, machineEnd, stageColor(preinfusion ? 1 : 0));
    if (Number.isFinite(finishingStart) && finishingStart <= end)
      phases.push({label: "Finishing", start: finishingStart, end,
        ...phasePaint(chartColors.outside), outside: true});
    return phases;
  }

  function phaseLabel(phase) {
    return phase.label + " " + (phase.end - phase.start).toFixed(1) + " s";
  }

  function pressureTarget(shot, phase, pressure, origin) {
    const pump = shot.stage_definitions?.[phase.index]?.pump;
    if (pump?.target !== "pressure") return null;
    const ramp = pump.curve && pump.curve !== "hold";
    if (!ramp && Number.isFinite(pump.end)) return () => pump.end;
    let anchor = pump.start?.value;
    if (pump.start?.source === "previous_command") {
      anchor = shot.stage_trace?.find(event => event.stage === phase.index - 1 &&
        event.reason === "stage_exit" && event.action === 1)?.target;
    } else if (pump.start?.source === "actual" || pump.end?.source === "actual") {
      const sample = pressure.findLast(row => row[0] <= phase.start);
      anchor = sample && phase.start - sample[0] <= 0.6 ? sample[1] : null;
    }
    if (!Number.isFinite(anchor)) return null;
    if (!ramp) return () => anchor;
    if (!["stage_time", "shot_time"].includes(pump.axis) || !(pump.span > 0)) return null;
    return time => {
      const elapsed = time - (pump.axis === "stage_time" ? phase.start : origin);
      let fraction = Math.min(1, Math.max(0, elapsed / pump.span));
      if (pump.curve === "ease_out") fraction = 1 - (1 - fraction) ** 2;
      if (pump.curve === "ease_in_out") fraction *= fraction * (3 - 2 * fraction);
      return anchor + (pump.end - anchor) * fraction;
    };
  }

  function recordedPhases(shot, clock) {
    const scalar = shotPhases(clock);
    if (shot.recipe?.profile_kind !== "stages" && !shot.stage_trace?.length) return scalar;
    const phases = scalar.filter(item => item.label === "Preheat");
    if (!Number.isFinite(clock.pumpStart)) return phases;
    const stop = clock.finishingStart ?? clock.end;
    const count = shot.recipe?.stage_count;
    let index = 0, start = clock.pumpStart, last = start, observed = false;
    const add = end => {
      phases.push({index, start, end, label: shot.stage_definitions?.[index]?.name ||
        "Stage " + (index + 1), ...phasePaint(stageColor(index))});
      start = end;
    };
    for (const event of shot.stage_trace || []) {
      const observedAt = clock.pumpStart + event.elapsed_ms / 1000;
      if (event.stage !== index || !Number.isInteger(event.elapsed_ms) ||
          observedAt < last || observedAt > stop + .001) break;
      // The request offset and the observed endpoint are independently
      // rounded to milliseconds in the native display handoff.
      const time = Math.min(observedAt, stop);
      observed = true;
      last = time;
      if (event.reason === "entered" || event.reason === "pump_on") continue;
      if (event.reason === "stage_exit" && event.action === 1 && index + 1 < count) {
        add(time);
        index++;
        continue;
      }
      add(time);
      observed = false;
      break;
    }
    if (observed) add(index === count - 1 && shot.status !== "interrupted" ? stop : last);
    if (Number.isFinite(stop) && stop - start > .001)
      phases.push({start, end: stop, label: "Unobserved", unknown: true,
        color: chartColors.outside, background: "transparent"});
    return phases.concat(scalar.filter(item => item.label === "Finishing"));
  }

export {liveTemperatureProfile, captureModeDisplay, cleaningFlushLabel, shotPhases, recordedPhases, phaseLabel, pressureTarget};
