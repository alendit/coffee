const pumpLabels = {off: "Pump off", drive: "Drive", water_flow: "Inlet flow", pressure: "Pressure",
  time: "Time priority"};
const pumpUnits = {off: "", drive: "%", water_flow: "mL/s", pressure: "bar"};
const curveLabels = {hold: "Hold", linear: "Linear", ease_out: "Ease-out", ease_in_out: "Ease-in-out"};
const axes = {
  stage_time: ["Stage time", "s"], shot_time: ["Shot time", "s"],
  stage_water: ["Estimated stage water", "mL"], shot_water: ["Estimated shot water", "mL"],
  water_from_stage: ["Estimated water from stage", "mL"], pressure: ["Pressure", "bar"],
  water_flow: ["Estimated inlet flow", "mL/s"], cup_weight: ["Cup weight", "g"], cup_flow: ["Cup flow", "g/s"],
};
const compare = {gte: "≥", lte: "≤", gt: ">", lt: "<"};
const actions = {advance: "Advance", finish: "Finish", abort: "Abort"};

export function isRecipeDraft(profile) {
  return !profile?.definition || !!profile.draft_reasons?.length ||
    !!profile.adaptations?.some(adaptation => !adaptation.accepted);
}

export function recipeType(recipe) {
  if (recipe.profile_kind === "draft" || recipe.profile && isRecipeDraft(recipe.profile)) return "Draft";
  return recipe.profile_kind === "stages" || recipe.profile ? "Stage profile" : "Victoria recipe";
}

function showValue(value, unit) {
  return Number.isFinite(value) ? Number(value.toFixed(3)) + (unit === "%" ? "%" : " " + unit) : "—";
}

function countTimeStageNames(pump, stages) {
  if (pump?.target !== "time" || !Array.isArray(pump.count_time_from) ||
      !pump.count_time_from.length) return "";
  return pump.count_time_from.map(index => Number.isInteger(index) && stages[index] ?
    (index + 1) + " " + stages[index].name : "Unresolved stage reference").join(", ");
}

function showPump(pump, stages = []) {
  if (pump.target === "off") return pumpLabels.off;
  if (pump.target === "time") {
    const target = pumpLabels.time + " · " + showValue(pump.output_g, "g") +
      " cup output in " + showValue(pump.duration_s, "s");
    const countFrom = countTimeStageNames(pump, stages);
    return countFrom ? target + " · Count time from " + countFrom : target;
  }
  if (typeof pump.end === "object" && pump.end?.source === "actual") return "Hold " +
    (pump.target === "water_flow" ? "estimated inlet flow" : pumpLabels[pump.target].toLowerCase()) + " at entry";
  return showValue(pump.end, pumpUnits[pump.target]);
}

function showExit(exit, stages, predictive = false) {
  const axis = axes[exit.axis];
  const origin = exit.axis === "water_from_stage" ?
    " " + ((exit.from_stage ?? 0) + 1) + " (" + (stages[exit.from_stage]?.name || "Choose stage") + ")" : "";
  const name = predictive && exit.axis === "cup_weight" ? "Predicted cup weight" : axis?.[0];
  return actions[exit.action] + " · " + name + origin + " " + compare[exit.op] +
    " " + showValue(exit.value, axis?.[1]);
}

export function createRecipePresentation(document) {
  function node(tag, text, className) {
    const element = document.createElement(tag);
    if (text !== undefined) element.textContent = text;
    if (className) element.className = className;
    return element;
  }

  function button(label, handler, className = "secondary recipe-compact-button") {
    const element = node("button", label, className);
    element.type = "button";
    element.addEventListener("click", handler);
    return element;
  }

  function disclosure(label, children, className = "recipe-section") {
    const detail = node("details", undefined, className);
    detail.append(node("summary", label), ...children);
    return detail;
  }

  function conditions(values) {
    const list = node("ul", undefined, "recipe-conditions");
    for (const text of values) list.append(node("li", text));
    return list;
  }

  function showAdaptations(profile, editable = false, onChange = () => {}) {
    const groups = new Map();
    for (const item of profile?.adaptations || []) {
      if (!groups.has(item.message)) groups.set(item.message, []);
      groups.get(item.message).push(item);
    }
    return [...groups].map(([message, items]) => {
      const stages = [...new Set(items.map(item => item.stage).filter(index => index !== undefined))]
        .map(index => (index + 1) + " " + (profile.definition?.stages[index]?.name || ""));
      const stage = stages.length ? (stages.length > 1 ? "Stages " : "Stage ") +
        stages.join(", ") + " · " : "";
      const accepted = items.every(item => item.accepted === true);
      const wrap = node("div", undefined, "recipe-warning");
      if (editable) {
        const label = node("label");
        const input = node("input");
        input.type = "checkbox";
        input.checked = accepted;
        input.indeterminate = !accepted && items.some(item => item.accepted === true);
        input.addEventListener("change", () => {
          for (const item of items) item.accepted = input.checked;
          onChange();
        });
        label.append(input, node("span", stage + message));
        wrap.append(label);
      } else {
        wrap.append(node("p", stage + message + (accepted ? " · Accepted" : " · Review required")));
      }
      return wrap;
    });
  }

  function review(recipe) {
    const profile = recipe.profile;
    const plan = recipe.effective_plan;
    const stages = profile?.definition?.stages || plan?.stages || [];
    const root = node("div");
    root.append(node("h2", recipe.name), node("p",
      recipeType(recipe) + (recipe.revision ? " · v" + recipe.revision : "") +
      (profile?.origin && profile.origin !== "manual" ? " · " + profile.origin : ""),
      "recipe-subtitle muted"));
    root.className = "recipe-reader-body";
    const metrics = node("dl", undefined, "recipe-metrics");
    const hasTime = Number.isFinite(recipe.target_time_s);
    const duration = hasTime ? showValue(recipe.target_time_s, "s") : stages.length ? String(stages.length) : "—";
    const temperatures = stages.map(stage => stage.temperature_c ?? recipe.target_temperature_c)
      .filter(Number.isFinite);
    const distinctTemperatures = [...new Set(temperatures)];
    let temperature = showValue(recipe.target_temperature_c, "°C");
    if (profile && temperatures.length) {
      if (temperatures.length !== stages.length) temperature = "Varies";
      else if (distinctTemperatures.length === 1) temperature = showValue(temperatures[0], "°C");
      else temperature = Math.min(...temperatures) + "–" + Math.max(...temperatures) + " °C";
    }
    for (const [label, value] of [
      ["Dose", showValue(recipe.coffee_weight_g, "g")],
      ["Yield", showValue(recipe.target_output_g, "g")],
      [!hasTime && stages.length ? "Stages" : "Time", duration],
      ["Temperature", temperature],
    ]) {
      const metric = node("div");
      metric.append(node("dt", label), node("dd", value));
      metrics.append(metric);
    }
    root.append(metrics);
    if (!profile && (recipe.coffee_beans || Number.isInteger(recipe.grind_number) ||
        recipe.preinfusion_enabled === true)) {
      const preparation = node("dl", undefined, "recipe-preparation");
      if (recipe.coffee_beans) preparation.append(node("dt", "Beans"), node("dd", recipe.coffee_beans));
      if (Number.isInteger(recipe.grind_number)) preparation.append(node("dt", "Grind"),
        node("dd", String(recipe.grind_number) + (recipe.grind_letter || "")));
      if (recipe.preinfusion_enabled === true) {
        const pressure = Number.isFinite(recipe.preinfusion_target_pressure_mbar) ?
          (recipe.preinfusion_target_pressure_mbar / 1000).toFixed(1) + " bar" : "target pressure";
        const hold = Number.isFinite(recipe.pressurized_bloom_duration_s) ?
          recipe.pressurized_bloom_duration_s : 0;
        const bloom = Number.isFinite(recipe.bloom_duration_s) ? recipe.bloom_duration_s : 0;
        preparation.append(node("dt", "Preinfusion"), node("dd",
          recipe.preinfusion_start_percent + "% to " + pressure +
          (hold > 0 ? " · " + hold + " s pressurized bloom" : "") +
          " · " + bloom + " s pump-off bloom"));
      }
      root.append(preparation);
    }
    if (stages.length) {
      root.append(node("h3", "Shot sequence"));
      const sequence = node("ol", undefined, "recipe-sequence");
      for (const stage of stages) {
        const item = node("li");
        const detail = node("details", undefined, "recipe-stage");
        const summary = node("summary");
        const target = node("span", stage.pump ? showPump(stage.pump, stages) : stage.target);
        if (stage.pump) target.dataset.pump = stage.pump.target;
        summary.append(node("strong", stage.name), target);
        const body = node("div", undefined, "recipe-stage-body");
        if (stage.pump) {
          const curve = stage.pump.curve || "hold";
          if (curve !== "hold") {
            const start = stage.pump.start;
            const origin = start.source === "actual" ? "actual at entry" :
              start.source === "previous_command" ? "previous command" :
              showValue(start.value, pumpUnits[stage.pump.target]);
            const axis = axes[stage.pump.axis];
            body.append(node("p", curveLabels[curve] + " from " + origin + " over " +
              showValue(stage.pump.span, axis[1]) + " · " + axis[0]));
          }
          if (stage.limit) body.append(node("p", pumpLabels[stage.limit.target] + " ceiling · " +
            showValue(stage.limit.value, pumpUnits[stage.limit.target])));
          const temperature = stage.temperature_c || recipe.target_temperature_c;
          body.append(node("p", "Brew temperature reference · " +
            (temperature ? showValue(temperature, "°C") : "Machine setting")));
          if (stage.exits.length) body.append(conditions(stage.exits.map(exit => showExit(exit, stages))));
          else body.append(node("p", "Uses whole-shot or manual stop.", "muted"));
        } else {
          body.append(node("p", "Brew temperature reference · " + plan.temperature));
          body.append(conditions((stage.conditions || []).map(([name, value]) => name + " · " + value)));
        }
        detail.append(summary, body);
        item.append(detail);
        sequence.append(item);
      }
      root.append(sequence);
    }
    const finish = profile?.definition?.finish || [];
    if (plan || profile?.definition) {
      root.append(node("h3", "Finish rules"));
      if (plan) root.append(node("p", plan.finish));
      else if (finish.length) root.append(conditions(finish.map(exit => showExit(exit, stages, true))));
      else root.append(node("p", "Stage exits and manual stop."));
    }
    for (const message of profile?.draft_reasons || []) root.append(node("p", message, "recipe-warning"));
    root.append(...showAdaptations(profile));
    if (profile?.notes) root.append(disclosure("Notes", [node("p", profile.notes, "recipe-notes")]));
    if (profile?.original) root.append(disclosure("Original profile", [node("pre", profile.original)]));
    const definition = profile?.definition || plan;
    if (definition) root.append(disclosure("Effective definition", [
      node("pre", JSON.stringify(definition, null, 2))]));
    return root;
  }

  function field(label, options, update) {
    const wrapper = node("label", label);
    const input = node(options.choices ? "select" : options.multiline ? "textarea" : "input");
    if (options.choices) {
      for (const [value, text] of options.choices) {
        const item = node("option", text);
        item.value = value;
        input.append(item);
      }
    } else {
      if (!options.multiline) input.type = options.number ? "number" : "text";
      if (options.number) { input.min = options.minimum ?? 0; input.step = options.step || "any"; }
      if (options.maximum !== undefined) input.max = options.maximum;
      if (options.maxLength) input.maxLength = options.maxLength;
      if (options.placeholder) input.placeholder = options.placeholder;
      if (options.multiline) input.rows = 3;
    }
    input.value = options.value ?? "";
    input.addEventListener(options.choices ? "change" : "input", () =>
      update(options.number ? (input.value === "" ? null : Number(input.value)) : input.value));
    if (options.full) wrapper.className = "recipe-full-field";
    if (options.className) wrapper.className = options.className;
    wrapper.append(input);
    return wrapper;
  }

  function newStage(index) {
    return {name: "Stage " + (index + 1), pump: {target: "pressure", end: 6},
      exits: [{axis: "stage_time", op: "gte", value: 15, action: "advance"}]};
  }

  function stageEditor(recipe, handlers, openStages) {
    const {profile} = recipe;
    const definition = profile.definition;
    const rows = [];
    const title = node("div", undefined, "recipe-title-row");
    title.append(node("h2", handlers.importing ? "Review import" :
      recipe.revision ? "Edit stage profile" : "New stage profile"), button("Cancel", handlers.cancel));
    rows.push(title);
    if (profile.origin && profile.origin !== "manual") rows.push(node("p",
      profile.origin, "recipe-subtitle muted"));
    const header = node("div", undefined, "recipe-form-grid");
    header.append(field("Name", {value: recipe.name, full: true, maxLength: 64},
      value => { recipe.name = value; }));
    for (const [key, label, max] of [
      ["coffee_weight_g", "Dose · g", 100], ["target_output_g", "Expected yield · g", 2000],
      ["target_time_s", "Expected time · s", 600], ["target_temperature_c", "Default temperature · °C", 150],
    ]) header.append(field(label, {value: recipe[key], number: true, maximum: max},
      value => { recipe[key] = value; }));
    rows.push(header);
    const save = button(isRecipeDraft(profile) ? "Save draft" : "Save recipe", handlers.save, "");
    save.id = "recipe-stage-save";
    save.disabled = handlers.disabled;
    for (const reason of profile.draft_reasons || []) rows.push(node("p", reason, "recipe-warning"));
    rows.push(...showAdaptations(profile, true, () => {
      save.textContent = isRecipeDraft(profile) ? "Save draft" : "Save recipe";
    }));

    function editRules(exits, stageIndex, onEdit) {
      const wholeShot = stageIndex === undefined;
      const list = node("div", undefined, "recipe-editor-exits");
      for (const [index, exit] of exits.entries()) {
        const row = node("div", undefined, "recipe-exit-form");
        const keys = Object.keys(axes).filter(key =>
          !wholeShot || !["stage_time", "stage_water"].includes(key));
        row.append(
          field("Condition", {value: exit.axis, className: "recipe-exit-axis",
            choices: keys.map(key => [key, axes[key][0]])}, value => {
            exit.axis = value;
            if (value === "water_from_stage") exit.from_stage = 0;
            else delete exit.from_stage;
            if (wholeShot && value === "cup_weight") { exit.op = "gte"; exit.action = "finish"; }
            handlers.render();
          }),
          field("When", {value: exit.op, choices: Object.entries(compare)}, value => {
            exit.op = value;
            onEdit?.();
          }),
          field(axes[exit.axis]?.[1] || "Value", {number: true, value: exit.value}, value => {
            exit.value = value;
            onEdit?.();
          }),
          field("Action", {value: exit.action, choices: Object.entries(actions).filter(([key]) =>
            !wholeShot || key !== "advance")}, value => {
            exit.action = value;
            onEdit?.();
          }),
          button("Remove", () => { exits.splice(index, 1); handlers.render(); }));
        if (exit.axis === "water_from_stage") {
          const choices = definition.stages.slice(0, wholeShot ? undefined : stageIndex + 1)
            .map((stage, i) => [String(i), (i + 1) + " · " + stage.name]);
          row.append(field("Count from stage", {value: exit.from_stage ?? "", className: "recipe-exit-origin",
            choices: [["", "Choose stage"], ...choices]}, value => {
            exit.from_stage = value === "" ? null : Number(value);
          }));
        }
        list.append(row);
      }
      const add = button("Add condition", () => {
        exits.push({axis: wholeShot ? "cup_weight" : "stage_time", op: "gte",
          value: wholeShot ? 36 : 10, action: wholeShot ? "finish" : "advance"});
        handlers.render();
      });
      add.disabled = exits.length >= 6;
      list.append(add);
      return list;
    }

    if (definition) {
      const stageNameRefreshers = new Map();
      function registerStageNameRefresher(index, refresh) {
        if (!Number.isInteger(index)) return;
        if (!stageNameRefreshers.has(index)) stageNameRefreshers.set(index, []);
        stageNameRefreshers.get(index).push(refresh);
      }
      function refreshStageName(index, value) {
        for (const refresh of stageNameRefreshers.get(index) || []) refresh(value);
      }
      function timeCountScope(pump, stageIndex, targetStage) {
        const scope = node("fieldset", undefined,
          "recipe-full-field recipe-time-count-scope");
        scope.append(node("legend", "Count time from"));
        const list = node("ul", undefined, "recipe-conditions");
        const references = Array.isArray(pump.count_time_from) ? pump.count_time_from : [];
        for (const [sourceIndex, sourceStage] of definition.stages.slice(0, stageIndex).entries()) {
          const item = node("li");
          const label = node("label");
          const input = node("input");
          input.type = "checkbox";
          input.checked = references.includes(sourceIndex);
          input.dataset.countTimeStage = String(sourceIndex);
          input.dataset.countTimeTargetStage = String(stageIndex);
          const name = node("span", (sourceIndex + 1) + " " + sourceStage.name);
          registerStageNameRefresher(sourceIndex, () => {
            name.textContent = (sourceIndex + 1) + " " + sourceStage.name;
          });
          input.addEventListener("change", () => {
            const next = Array.isArray(pump.count_time_from) ?
              [...pump.count_time_from] : [];
            if (input.checked) {
              if (!next.includes(sourceIndex)) next.push(sourceIndex);
            } else {
              for (let index = next.length - 1; index >= 0; index--) {
                if (next[index] === sourceIndex) next.splice(index, 1);
              }
            }
            if (next.length) pump.count_time_from = next;
            else delete pump.count_time_from;
            handlers.render({targetStage, sourceIndex});
          });
          label.append(input, name);
          item.append(label);
          list.append(item);
        }

        const current = node("li");
        const currentLabel = node("label");
        const currentInput = node("input");
        currentInput.type = "checkbox";
        currentInput.checked = true;
        currentInput.disabled = true;
        currentInput.dataset.timeScopeCurrent = String(stageIndex);
        const currentName = node("span");
        const updateCurrent = () => {
          currentName.textContent = (stageIndex + 1) + " " +
            definition.stages[stageIndex].name + " · always included";
        };
        updateCurrent();
        registerStageNameRefresher(stageIndex, updateCurrent);
        currentLabel.append(currentInput, currentName);
        current.append(currentLabel);
        list.append(current);
        scope.append(list);

        function warning(message, referenceIndex) {
          const row = node("div", undefined, "recipe-warning");
          if (referenceIndex !== undefined)
            row.dataset.countTimeInvalidIndex = String(referenceIndex);
          row.append(node("span", message));
          return row;
        }
        if (pump.count_time_from !== undefined && !Array.isArray(pump.count_time_from)) {
          const row = warning("Invalid count-time stage references.");
          row.append(button("Clear references", () => {
            delete pump.count_time_from;
            handlers.render();
          }));
          scope.append(row);
        } else if (Array.isArray(pump.count_time_from)) {
          const seen = new Set();
          pump.count_time_from.forEach((reference, referenceIndex) => {
            const duplicate = seen.has(reference);
            seen.add(reference);
            const eligible = Number.isInteger(reference) && reference >= 0 &&
              reference < stageIndex && !duplicate;
            if (eligible) return;
            const row = warning("", referenceIndex);
            if (Number.isInteger(reference) && reference >= 0 &&
                reference < definition.stages.length) {
              const referenceStage = definition.stages[reference];
              const detail = node("span");
              const updateDetail = () => {
                detail.textContent = (reference + 1) + " " + referenceStage.name +
                  (duplicate ? " is repeated." : " is after this Time stage.");
              };
              updateDetail();
              registerStageNameRefresher(reference, updateDetail);
              row.append(detail);
            } else {
              row.children[0].textContent = reference === null ?
                "Selected stage was deleted. Remove this reference before saving." :
                "Unresolved count-time stage reference (" + String(reference) + ").";
            }
            row.append(button("Remove reference", () => {
              pump.count_time_from.splice(referenceIndex, 1);
              if (!pump.count_time_from.length) delete pump.count_time_from;
              handlers.render();
            }));
            scope.append(row);
          });
        }
        return scope;
      }

      const top = node("div", undefined, "recipe-title-row recipe-section");
      const add = button("Add stage", () => {
        openStages.add(definition.stages.length);
        definition.stages.push(newStage(definition.stages.length));
        handlers.render();
      });
      add.disabled = definition.stages.length >= 16;
      top.append(node("h3", "Shot sequence"), add);
      rows.push(top);
      const sequence = node("div", undefined, "recipe-sequence");
      for (const [index, stage] of definition.stages.entries()) {
        const detail = node("details", undefined, "recipe-stage");
        const summary = node("summary");
        const caption = node("strong", stage.name);
        const target = node("span", showPump(stage.pump, definition.stages));
        summary.append(caption, target);
        registerStageNameRefresher(index, value => { caption.textContent = value; });
        if (stage.pump.target === "time") {
          const references = Array.isArray(stage.pump.count_time_from) ?
            stage.pump.count_time_from : [];
          for (const reference of references) {
            registerStageNameRefresher(reference, () => {
              target.textContent = showPump(stage.pump, definition.stages);
            });
          }
        }
        detail.open = openStages.has(index);
        detail.addEventListener("toggle", () => {
          if (detail.open) openStages.add(index); else openStages.delete(index);
        });
        const body = node("div", undefined, "recipe-stage-body");
        const order = node("div", undefined, "recipe-actions recipe-stage-order");
        const up = button("Move up", () => handlers.move(index, index - 1));
        const down = button("Move down", () => handlers.move(index, index + 1));
        up.disabled = index === 0;
        down.disabled = index + 1 === definition.stages.length;
        order.append(up, down, button("Remove stage", () => handlers.move(index, null)));
        const form = node("div", undefined, "recipe-form-grid");
        const pump = stage.pump;
        const curve = pump.curve || "hold";
        const heldActual = pump.end?.source === "actual";
        const rampAdvance = pump.target === "pressure" && curve !== "hold" && pump.axis === "stage_time" ?
          button("", () => {
            if (rampAdvance.disabled) return;
            stage.exits.push({axis: "stage_time", op: "gte", value: pump.span, action: "advance"});
            handlers.render();
          }) : null;
        function refreshRampAdvance() {
          if (!rampAdvance) return;
          const validSpan = Number.isFinite(pump.span) && pump.span >= 0.000001;
          rampAdvance.textContent = validSpan ? "Add advance at " + pump.span + " s" : "Add advance at ramp end";
          rampAdvance.disabled = !validSpan || stage.exits.length >= 6 || stage.exits.some(exit =>
            exit.axis === "stage_time" && exit.op === "gte" && exit.value === pump.span && exit.action === "advance");
        }
        refreshRampAdvance();
        const limitTarget = pump.target === "pressure" ? "water_flow" :
          pump.target === "water_flow" || pump.target === "time" ? "pressure" : null;
        form.append(
          field("Stage name", {value: stage.name, maxLength: 64}, value => {
            stage.name = value;
            refreshStageName(index, value);
          }),
          field("Pump objective", {value: pump.target, choices: Object.entries(pumpLabels)}, value => {
            if (value === "time") {
              const timeExit = stage.exits?.find(exit => exit.axis === "stage_time" &&
                Number.isFinite(exit.value) && exit.value > 0);
              stage.pump = {target: value, output_g: 36,
                duration_s: timeExit?.value || 30};
            } else {
              stage.pump = {target: value,
                end: value === "pressure" ? 6 : value === "water_flow" ? 2 : 0};
            }
            delete stage.limit;
            handlers.render();
          }),
          field("Brew temperature · °C", {value: stage.temperature_c, number: true, maximum: 150},
            value => { if (value === null) delete stage.temperature_c; else stage.temperature_c = value; }));
        if (pump.target !== "off") {
          if (pump.target === "time") {
            form.append(
              field("Additional cup output · g", {value: pump.output_g, number: true,
                minimum: 0.000001}, value => { pump.output_g = value; }),
              field("Time target · s", {value: pump.duration_s, number: true,
                minimum: 0.000001}, value => { pump.duration_s = value; }),
              timeCountScope(pump, index, stage));
          } else {
            form.append(field("Transition", {value: heldActual ? "capture" : curve,
              choices: [...Object.entries(curveLabels), ["capture", "Hold actual at entry"]]}, value => {
              const next = {target: pump.target, end: heldActual ? 0 : pump.end};
              if (value === "capture") next.end = {source: "actual"};
              else if (value !== "hold") Object.assign(next, {curve: value,
                start: pump.start || {source: "actual"}, axis: pump.axis || "stage_time", span: pump.span || 5});
              stage.pump = next;
              handlers.render();
            }));
            if (!heldActual) form.append(field("Target · " + pumpUnits[pump.target],
              {value: pump.end, number: true}, value => { pump.end = value; }));
          }
          if (limitTarget) form.append(field(pumpLabels[limitTarget] + " ceiling · " + pumpUnits[limitTarget],
            {value: stage.limit?.value, number: true, placeholder: "Machine setting"}, value => {
              if (value === null) delete stage.limit; else stage.limit = {target: limitTarget, value};
            }));
          if (pump.target !== "time" && curve !== "hold") {
            const starts = [["actual", "Actual at entry"], ["literal", "Fixed value"]];
            if (index > 0 && definition.stages[index - 1].pump.target === pump.target ||
                pump.start.source === "previous_command") starts.push(["previous_command", "Previous command"]);
            form.append(field("Start from", {value: pump.start.source, choices: starts}, value => {
              pump.start = value === "literal" ? {source: value, value: 0} : {source: value};
              handlers.render();
            }));
            if (pump.start.source === "literal") form.append(field("Start · " + pumpUnits[pump.target],
              {number: true, value: pump.start.value}, value => { pump.start.value = value; }));
            form.append(
              field("Ramp axis", {value: pump.axis, choices: Object.keys(axes).slice(0, 4)
                .map(key => [key, axes[key][0]])}, value => { pump.axis = value; handlers.render(); }),
              field("Span · " + axes[pump.axis][1], {number: true, value: pump.span}, value => {
                pump.span = value;
                refreshRampAdvance();
              }));
          }
        }
        if (pump.target !== "time" &&
            Object.prototype.hasOwnProperty.call(pump, "count_time_from")) {
          const warning = node("div", undefined, "recipe-warning");
          warning.append(node("span", "Count time references only apply to Time priority."),
            button("Clear references", () => {
              delete pump.count_time_from;
              handlers.render();
            }));
          form.append(warning);
        }
        const exits = editRules(stage.exits, index, rampAdvance ? refreshRampAdvance : undefined);
        if (rampAdvance) exits.append(rampAdvance);
        body.append(order, form, node("h3", "Exits"), exits);
        detail.append(summary, body);
        sequence.append(detail);
      }
      rows.push(sequence, node("h3", "Finish rules"), editRules(definition.finish));
    }
    const notes = field("Notes", {value: profile.notes, multiline: true}, value => { profile.notes = value; });
    notes.className = "recipe-section";
    rows.push(notes);
    const footer = node("div", undefined, "recipe-actions");
    if (profile.original) rows.push(disclosure("Original profile", [node("pre", profile.original)]));
    footer.append(save);
    rows.push(footer);
    return rows;
  }
  return {node, button, review, stageEditor, newStage};
}
