function createStarRating(document, host, key, title, onChange) {
  function add(parent, tag, className, text) {
    const node = document.createElement(tag);
    node.className = className;
    if (text !== undefined) node.textContent = text;
    parent.appendChild(node);
    return node;
  }

  const group = add(host, "div", "review-rating");
  group.setAttribute("role", "radiogroup");
  group.setAttribute("aria-labelledby", "review-label-" + key);
  const heading = add(group, "div", "review-rating-heading");
  add(heading, "span", "review-label", title).id = "review-label-" + key;
  const score = add(heading, "span", "review-score");
  score.setAttribute("aria-hidden", "true");
  const row = add(group, "div", "review-rating-row");
  const zero = add(row, "label", "review-zero", "0");
  const stars = add(row, "div", "review-stars");
  const fill = add(stars, "span", "review-star-fill");
  const clear = add(row, "label", "review-clear", "Clear");
  const radios = new Map();
  let value = null;

  function paint(points) {
    fill.style.clipPath = "inset(0 " + (100 - (points ?? 0) * 20) + "% 0 0)";
    score.textContent = points === null ? "Unrated" : points + " / 5";
  }

  function set(points) {
    value = points;
    radios.get(points).checked = true;
    group.dataset.unrated = String(points === null);
    paint(points);
  }

  for (let step = -1; step <= 10; step++) {
    const points = step < 0 ? null : step / 2;
    const parent = step < 0 ? clear : step === 0 ? zero : stars;
    const input = add(parent, "input", "review-radio");
    input.type = "radio";
    input.name = "review-" + key;
    input.value = points === null ? "" : String(points);
    input.setAttribute("aria-label", points === null ? "Unrated" :
      points + (points === 1 ? " star" : " stars"));
    radios.set(points, input);
    input.addEventListener("change", () => {
      if (input.checked) { set(points); onChange(); }
    });
    input.addEventListener("pointerenter", event => {
      if (event.pointerType === "mouse" && !input.matches(":disabled")) paint(points);
    });
  }
  row.addEventListener("pointerleave", () => paint(value));
  set(null);
  return {set, get value() { return value; }};
}

export function createShotReview({api, byId, document, readReview}) {
  const panel = byId("shot-review");
  const fields = byId("shot-review-fields");
  const status = byId("shot-review-status");
  const reload = byId("reload-shot-review");
  const save = byId("save-shot-review");
  const share = byId("share-shot");
  const notes = byId("review-notes");
  const summary = byId("shot-review-summary");
  const scores = ["overall", "sweetness", "smoothness", "acidity"];
  const ratings = {};
  for (const key of scores) ratings[key] = createStarRating(document, byId("review-scores"),
    key, key === "overall" ? "Overall" : key[0].toUpperCase() + key.slice(1), changed);

  let shotId = "", generation = 0, saved = null;
  let pending = false;
  let modifier = null;
  const modifiers = ["cappuccino", "americano", "milk", "sugar"];
  function setModifier(choice) {
    modifier = choice;
    for (const name of modifiers)
      byId("modifier-" + name).setAttribute("aria-pressed", String(name === choice));
  }
  for (const name of modifiers) {
    byId("modifier-" + name).addEventListener("click", () => {
      setModifier(modifier === name ? null : name);
      changed();
    });
  }
  const path = () => "/v1/shots/" + encodeURIComponent(shotId) + "/review";

  function draft() {
    const review = {revision: saved.revision, notes: notes.value};
    if ("modifier" in saved) review.modifier = modifier;
    for (const key of scores) review[key] = ratings[key].value;
    return review;
  }

  function changed() {
    if (!saved || fields.disabled) return;
    const value = draft();
    const tooLong = new TextEncoder().encode(value.notes).length > 384;
    save.disabled = tooLong || ["notes", "modifier", ...scores].every(key => saved[key] === value[key]);
    status.textContent = tooLong ? "Shorten the notes to 384 UTF-8 bytes to save." :
      save.disabled ? "" : "Unsaved changes";
  }

  function display(value) {
    saved = value;
    byId("review-modifier").hidden = !("modifier" in value);
    setModifier(value.modifier ?? null);
    for (const key of scores) ratings[key].set(value[key] ?? null);
    notes.value = value.notes;
    const overall = value.overall == null ? "" : "★ " + value.overall + " / 5";
    const label = modifiers.includes(modifier) ? modifier[0].toUpperCase() + modifier.slice(1) : "";
    summary.textContent = [overall, label].filter(Boolean).join(" · ");
    fields.disabled = false;
    save.disabled = true;
    reload.hidden = true;
  }

  async function load() {
    if (!shotId) return;
    const current = ++generation;
    fields.disabled = true;
    share.disabled = true;
    reload.hidden = true;
    status.textContent = "Loading review…";
    try {
      const value = await readReview(shotId, () => generation === current);
      if (generation !== current) return;
      display(value);
      status.textContent = "";
    } catch (error) {
      if (generation !== current) return;
      status.textContent = "Couldn’t load the review. " + error.message;
      reload.hidden = false;
    } finally {
      if (generation === current) share.disabled = false;
    }
  }

  reload.addEventListener("click", load);
  notes.addEventListener("input", changed);
  save.addEventListener("click", async () => {
    if (save.disabled || fields.disabled || !saved) return;
    const value = draft();
    const current = ++generation;
    fields.disabled = true;
    share.disabled = true;
    status.textContent = "Saving review…";
    try {
      const response = await api(path(), {method: "PUT", body: JSON.stringify(value)});
      if (generation !== current) return;
      display(response.value);
      status.textContent = "Review saved.";
    } catch (error) {
      if (generation !== current) return;
      status.textContent = error.status === 409 ?
        "This review changed elsewhere. Reload the saved review to edit the latest version." :
        "Save could not be confirmed. Reload to check the saved review. " + error.message;
      reload.hidden = false;
    } finally {
      if (generation === current) share.disabled = false;
    }
  });

  function select(id) {
    if (id === shotId) return;
    shotId = id;
    ++generation;
    saved = null;
    panel.hidden = !id;
    fields.disabled = true;
    save.disabled = true;
    reload.hidden = true;
    status.textContent = summary.textContent = notes.value = "";
    byId("review-modifier").hidden = true;
    setModifier(null);
    for (const key of scores) ratings[key].set(null);
    // Invalidate edits immediately, but leave the serialized read queue
    // available for the selected recording until the charts are visible.
    pending = !!id;
    share.disabled = pending;
  }
  function loadSelected(id) {
    if (!pending || shotId !== id) return;
    pending = false;
    return load();
  }
  function savedForShare(id) {
    if (id !== shotId || !saved || fields.disabled) {
      panel.open = true;
      throw new Error("Load the saved tasting review before sharing.");
    }
    return saved;
  }
  return {select, loadSelected, savedForShare};
}
