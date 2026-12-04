const BERLIN = "Europe/Berlin";
const DAY_MS = 86400000;
const PAGE_SIZE = 8;

const berlinPartsFormatter = new Intl.DateTimeFormat("en-GB", {
  timeZone: BERLIN, year: "numeric", month: "2-digit", day: "2-digit",
  hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23",
});
const berlinDayFormatter = new Intl.DateTimeFormat("en-GB", {
  timeZone: BERLIN, day: "numeric", month: "short",
});
const berlinFullDayFormatter = new Intl.DateTimeFormat("en-GB", {
  timeZone: BERLIN, day: "numeric", month: "short", year: "numeric",
});
const berlinMonthFormatter = new Intl.DateTimeFormat("en-GB", {
  timeZone: BERLIN, month: "long", year: "numeric",
});
const berlinTimeFormatter = new Intl.DateTimeFormat("en-GB", {
  timeZone: BERLIN, hour: "2-digit", minute: "2-digit", hourCycle: "h23",
});
const grams = new Intl.NumberFormat("en-GB", {maximumFractionDigits: 1});
const yields = new Intl.NumberFormat("en-GB", {
  minimumFractionDigits: 1, maximumFractionDigits: 1,
});

function formatterParts(formatter, value) {
  const result = {};
  for (const part of formatter.formatToParts(new Date(value))) {
    if (part.type !== "literal") result[part.type] = Number(part.value);
  }
  return result;
}

export function berlinDateParts(epochMs) {
  if (!Number.isFinite(epochMs)) throw new TypeError("A finite timestamp is required.");
  const part = formatterParts(berlinPartsFormatter, epochMs);
  return {year: part.year, month: part.month, day: part.day,
    hour: part.hour, minute: part.minute, second: part.second};
}

export function berlinMidnightUtcUs(year, month, day) {
  const targetWallMs = Date.UTC(year, month - 1, day);
  let utcMs = targetWallMs;
  for (let attempt = 0; attempt < 3; attempt++) {
    const local = berlinDateParts(utcMs);
    const renderedWallMs = Date.UTC(local.year, local.month - 1, local.day,
      local.hour, local.minute, local.second);
    utcMs += targetWallMs - renderedWallMs;
  }
  return Math.round(utcMs * 1000);
}

function addDays(date, delta) {
  const value = new Date(Date.UTC(date.year, date.month - 1, date.day + delta));
  return {year: value.getUTCFullYear(), month: value.getUTCMonth() + 1,
    day: value.getUTCDate()};
}

function addMonths(year, month, delta) {
  const index = year * 12 + month - 1 + delta;
  const nextYear = Math.floor(index / 12);
  return {year: nextYear, month: index - nextYear * 12 + 1, day: 1};
}

function ordinal(date) {
  return Math.floor(Date.UTC(date.year, date.month - 1, date.day) / DAY_MS);
}

function dateFromOrdinal(value) {
  const date = new Date(value * DAY_MS);
  return {year: date.getUTCFullYear(), month: date.getUTCMonth() + 1,
    day: date.getUTCDate()};
}

function dateKey(date) {
  return [date.year, String(date.month).padStart(2, "0"),
    String(date.day).padStart(2, "0")].join("-");
}

function monthKey(date) {
  return [date.year, String(date.month).padStart(2, "0")].join("-");
}

function midnightUs(date) {
  return berlinMidnightUtcUs(date.year, date.month, date.day);
}

export function statisticsPeriodRange(period, nowMs = Date.now()) {
  const nowUs = Math.floor(nowMs * 1000) + 1;
  const today = berlinDateParts(nowMs);
  const monthStart = {year: today.year, month: today.month, day: 1};
  let fromDate = today;
  if (period === "month") fromDate = monthStart;
  else if (period === "seven") fromDate = addDays(today, -6);
  else if (period === "thirty") fromDate = addDays(today, -29);
  else if (period === "year") fromDate = addMonths(today.year, today.month, -11);
  else if (period !== "today") throw new RangeError("Unknown shot statistics period.");
  return {
    fromUtcUs: midnightUs(fromDate),
    toUtcUs: nowUs,
    fromDay: ordinal(fromDate),
    toDay: ordinal(today),
    todayDay: ordinal(today),
    dayKey: dateKey(today),
    monthKey: monthKey(today),
    monthStartUtcUs: midnightUs(monthStart),
    monthStartDay: ordinal(monthStart),
    retentionFromUtcUs: midnightUs(addMonths(today.year, today.month, -11)),
  };
}

export function normalizeStatisticsShot(item) {
  if (!item || typeof item.id !== "string" || !item.id ||
      !Number.isSafeInteger(item.start_utc_us) || item.start_utc_us < 0 ||
      typeof item.recipe_id !== "string" ||
      !Number.isInteger(item.recipe_revision) || item.recipe_revision < 1 ||
      typeof item.recipe_name !== "string") return null;
  const startedMs = item.start_utc_us / 1000;
  const day = berlinDateParts(startedMs);
  const dose = Number.isFinite(item.dry_dose_g) && item.dry_dose_g > 0 ?
    item.dry_dose_g : null;
  const yieldCg = Number.isSafeInteger(item.final_yield_cg) &&
      item.final_yield_cg >= 0 ? item.final_yield_cg : null;
  return {...item, startMs: startedMs, dayKey: dateKey(day),
    dayOrdinal: ordinal(day), dryDoseG: dose, yieldCg};
}

export function summarizeStatistics(items) {
  let doseCg = 0, doseCount = 0, yieldCg = 0, yieldCount = 0;
  for (const item of items) {
    if (Number.isFinite(item.dryDoseG) && item.dryDoseG > 0) {
      doseCg += Math.round(item.dryDoseG * 100);
      doseCount++;
    }
    if (Number.isSafeInteger(item.yieldCg) && item.yieldCg >= 0) {
      yieldCg += item.yieldCg;
      yieldCount++;
    }
  }
  return {
    count: items.length,
    doseCg,
    doseCount,
    doseG: items.length === 0 ? 0 : doseCount ? doseCg / 100 : null,
    yieldCount,
    averageYieldG: yieldCount ? yieldCg / yieldCount / 100 : null,
  };
}

function localDateLabel(day, options = {day: "numeric", month: "short"}) {
  return new Intl.DateTimeFormat("en-GB", {timeZone: BERLIN, ...options})
    .format(new Date(day * DAY_MS + 12 * 60 * 60 * 1000));
}

function clippedRangeLabel(startDay, endDay) {
  if (startDay === endDay) return localDateLabel(startDay);
  const start = dateFromOrdinal(startDay), end = dateFromOrdinal(endDay);
  if (start.year === end.year && start.month === end.month) {
    return start.day + "–" + end.day;
  }
  return localDateLabel(startDay) + "–" + localDateLabel(endDay);
}

export function groupStatistics(items, range, grain) {
  const bins = [];
  if (range.toDay < range.fromDay) return bins;
  if (grain === "day") {
    for (let day = range.fromDay; day <= range.toDay; day++) {
      bins.push({startDay: day, endDay: day, label: localDateLabel(day), items: []});
    }
  } else if (grain === "week") {
    const weekday = new Date(range.fromDay * DAY_MS).getUTCDay();
    let monday = range.fromDay - ((weekday + 6) % 7);
    while (monday <= range.toDay) {
      const startDay = Math.max(monday, range.fromDay);
      const endDay = Math.min(monday + 6, range.toDay);
      bins.push({startDay, endDay,
        label: clippedRangeLabel(startDay, endDay), items: []});
      monday += 7;
    }
  } else if (grain === "month") {
    const first = dateFromOrdinal(range.fromDay);
    let cursor = {year: first.year, month: first.month, day: 1};
    while (ordinal(cursor) <= range.toDay) {
      const next = addMonths(cursor.year, cursor.month, 1);
      const startDay = Math.max(ordinal(cursor), range.fromDay);
      const endDay = Math.min(ordinal(next) - 1, range.toDay);
      bins.push({startDay, endDay,
        label: localDateLabel(startDay, {month: "short"}), items: []});
      cursor = next;
    }
  } else {
    throw new RangeError("Unknown shot statistics grouping.");
  }

  for (const item of items) {
    if (item.dayOrdinal < range.fromDay || item.dayOrdinal > range.toDay) continue;
    let index;
    if (grain === "day") index = item.dayOrdinal - range.fromDay;
    else if (grain === "week") {
      const firstMonday = range.fromDay -
        ((new Date(range.fromDay * DAY_MS).getUTCDay() + 6) % 7);
      index = Math.floor((item.dayOrdinal - firstMonday) / 7);
    } else {
      const date = dateFromOrdinal(item.dayOrdinal);
      index = bins.findIndex(bin => {
        const first = dateFromOrdinal(bin.startDay);
        return first.year === date.year && first.month === date.month;
      });
    }
    if (index >= 0 && index < bins.length) bins[index].items.push(item);
  }
  for (const bin of bins) {
    bin.key = String(bin.startDay);
    bin.summary = summarizeStatistics(bin.items);
  }
  return bins;
}

function numberText(value) {
  return Number.isFinite(value) ? grams.format(value) : "—";
}

function doseText(summary) {
  if (summary.count === 0) return "0 g coffee";
  if (summary.doseCount === 0) return "Unavailable";
  return "~" + numberText(summary.doseG) + " g coffee";
}

function doseCoverageText(summary) {
  return summary.count === 0 ? "" :
    summary.doseCount + "/" + summary.count + " doses known";
}

function yieldText(summary) {
  return summary.averageYieldG === null ? "Unavailable" :
    numberText(summary.averageYieldG) + " g";
}

function yieldCoverageText(summary) {
  return summary.count === 0 ? "" :
    summary.yieldCount + "/" + summary.count + " weighed";
}

function metricValue(summary, measure) {
  if (measure === "count") return summary.count;
  if (measure === "dose") return summary.doseG;
  return summary.averageYieldG;
}

function metricLabel(summary, measure) {
  if (measure === "count") return summary.count + " shots";
  if (measure === "dose") return summary.doseG === null ?
    "Dose unavailable" : doseText(summary);
  return summary.averageYieldG === null ? "No measured yield" :
    yieldText(summary) + " average yield";
}

function niceMaximum(value) {
  if (!(value > 0)) return 1;
  const magnitude = 10 ** Math.floor(Math.log10(value));
  const normalized = value / magnitude;
  return (normalized <= 1 ? 1 : normalized <= 2 ? 2 :
    normalized <= 5 ? 5 : 10) * magnitude;
}

function tableCell(document, tag, text, className = "") {
  const node = document.createElement(tag);
  node.textContent = text;
  if (className) node.className = className;
  return node;
}

function addCoverageCell(document, row, tag, value, coverage) {
  const cell = document.createElement(tag);
  cell.appendChild(tableCell(document, "span", value));
  if (coverage) cell.appendChild(tableCell(document, "small", coverage));
  row.appendChild(cell);
}

export function createShotStatistics(dependencies) {
  const {byId, controller, document, runShotOperation,
    shotState, now = () => Date.now(), setTimeout: schedule = setTimeout,
    clearTimeout: cancel = clearTimeout} = dependencies;
  const state = shotState.shotStatistics;
  let active = false, midnightTimer = null, pendingRefresh = false;
  let pendingRange = false;
  let currentBins = [], currentPageBins = [], currentPageSize = 7;

  const visible = () => active && !document.hidden &&
    byId("shots-view").hidden === false &&
    byId("shot-statistics-pane").hidden === false;
  const current = sequence => sequence === state.sequence && visible();
  const setText = (id, value) => { byId(id).textContent = value; };

  function filteredRows() {
    return state.recipeId === "all" ? state.items :
      state.items.filter(item => item.recipe_id === state.recipeId);
  }

  function renderStatus() {
    const status = byId("shot-statistics-status");
    const retry = byId("shot-statistics-retry");
    if (state.loading) {
      status.hidden = false;
      status.textContent = "Loading completed shots…";
      retry.hidden = true;
    } else if (state.error) {
      status.hidden = false;
      status.textContent = state.error;
      retry.hidden = false;
      retry.disabled = !controller.connected;
    } else if (!controller.connected && !state.loaded) {
      status.hidden = false;
      status.textContent = "Connect to load shot statistics.";
      retry.hidden = false;
      retry.disabled = true;
    } else {
      status.hidden = true;
      retry.hidden = true;
    }
  }

  function renderRecipeFilter(items) {
    const select = byId("shot-statistics-recipe");
    const names = new Map();
    for (const item of items) {
      const existing = names.get(item.recipe_id);
      if (!existing || item.start_utc_us > existing.start_utc_us) {
        names.set(item.recipe_id, {name: item.recipe_name,
          start_utc_us: item.start_utc_us});
      }
    }
    select.replaceChildren();
    const all = document.createElement("option");
    all.value = "all"; all.textContent = "All recipes"; select.appendChild(all);
    for (const [id, record] of Array.from(names.entries()).sort((a, b) =>
      a[1].name.localeCompare(b[1].name) || a[0].localeCompare(b[0]))) {
      const option = document.createElement("option");
      option.value = id; option.textContent = record.name;
      select.appendChild(option);
    }
    if (state.recipeId !== "all" && names.has(state.recipeId)) {
      select.value = state.recipeId;
    } else {
      state.recipeId = "all";
      select.value = "all";
    }
  }

  function renderMetrics(items, range) {
    const todayItems = items.filter(item => item.dayKey === range.dayKey &&
      item.start_utc_us < range.toUtcUs);
    const monthItems = items.filter(item => item.dayOrdinal >= range.monthStartDay &&
      item.dayOrdinal <= range.toDay && item.start_utc_us < range.toUtcUs);
    const today = summarizeStatistics(todayItems);
    const month = summarizeStatistics(monthItems);
    setText("shot-statistics-today-count", today.count + " shot" +
      (today.count === 1 ? "" : "s"));
    setText("shot-statistics-today-dose", doseText(today));
    setText("shot-statistics-today-coverage", doseCoverageText(today));
    setText("shot-statistics-month-count", month.count + " shot" +
      (month.count === 1 ? "" : "s"));
    setText("shot-statistics-month-dose", doseText(month));
    setText("shot-statistics-month-coverage", doseCoverageText(month));
  }

  function chartRowsForRange(items, range) {
    const periodItems = items.filter(item => item.dayOrdinal >= range.fromDay &&
      item.dayOrdinal <= range.toDay);
    return groupStatistics(periodItems, range, state.grain);
  }

  function renderChart(items, range) {
    currentBins = chartRowsForRange(items, range);
    const desktop = (byId("shot-statistics-pane").clientWidth || 0) > 550;
    const pageSize = state.grain === "month" && desktop ? 12 : 7;
    currentPageSize = pageSize;
    state.chartBack = Math.max(0, Math.min(state.chartBack,
      Math.ceil(currentBins.length / pageSize) - 1));
    const end = currentBins.length - state.chartBack * pageSize;
    const start = Math.max(0, end - pageSize);
    currentPageBins = currentBins.slice(start, end);
    const chart = byId("shot-statistics-chart");
    chart.replaceChildren();
    chart.style.setProperty?.("--statistics-columns", currentPageBins.length || 1);
    const values = currentPageBins.map(bin => metricValue(bin.summary, state.measure));
    const finite = values.filter(Number.isFinite);
    const maximum = niceMaximum(finite.length ? Math.max(...finite) : 0);
    setText("shot-statistics-axis-top", state.measure === "count" ?
      String(maximum) : numberText(maximum));
    setText("shot-statistics-axis-mid", state.measure === "count" ?
      String(Math.ceil(maximum / 2)) : numberText(maximum / 2));
    for (let index = 0; index < currentPageBins.length; index++) {
      const bin = currentPageBins[index], summary = bin.summary, value = values[index];
      const button = document.createElement("button");
      button.type = "button";
      button.className = "shot-statistics-bin";
      button.dataset.binKey = bin.key;
      button.setAttribute("aria-pressed",
        String(state.selectedBucket === bin.key));
      button.setAttribute("aria-label", bin.label + ": " +
        metricLabel(summary, state.measure) + ". Activate to view shots.");
      const valueNode = tableCell(document, "span",
        value === null ? "—" : (state.measure === "count" ?
          String(value) : numberText(value)), "shot-statistics-bin-value");
      const track = document.createElement("span");
      track.className = "shot-statistics-bin-track";
      const bar = document.createElement("span");
      bar.className = "shot-statistics-bin-bar";
      const height = Number.isFinite(value) && maximum > 0 ?
        Math.max(value === 0 ? 1 : 2, value / maximum * 100) : 0;
      bar.style.height = height + "%";
      track.appendChild(bar);
      const label = tableCell(document, "span", bin.label,
        "shot-statistics-bin-label");
      button.append(valueNode, track, label);
      button.addEventListener("click", () => {
        state.selectedBucket = state.selectedBucket === bin.key ? null : bin.key;
        state.tablePage = 0;
        render(items, now());
        setText("shot-statistics-announcement", state.selectedBucket ?
          bin.label + ", " + bin.summary.count + " completed shots." :
          "Showing recipe totals.");
      });
      chart.appendChild(button);
    }
    const pager = byId("shot-statistics-chart-pager");
    pager.hidden = currentBins.length <= currentPageBins.length;
    byId("shot-statistics-chart-previous").disabled = start === 0;
    byId("shot-statistics-chart-next").disabled = end >= currentBins.length;
    setText("shot-statistics-chart-page", currentPageBins.length ?
      currentPageBins[0].label + " – " +
        currentPageBins[currentPageBins.length - 1].label : "");
  }

  function renderTable(items) {
    const tableHead = byId("shot-statistics-table-head");
    const tableBody = byId("shot-statistics-table-body");
    const tableFoot = byId("shot-statistics-table-foot");
    tableHead.replaceChildren();
    tableBody.replaceChildren();
    tableFoot.replaceChildren();
    const back = byId("shot-statistics-detail-back");
    const selected = currentBins.find(bin => bin.key === state.selectedBucket) || null;
    const title = byId("shot-statistics-table-title");
    if (selected) {
      title.textContent = "Shots · " + selected.label;
      back.hidden = false;
      const header = document.createElement("tr");
      for (const name of ["Local time", "Recipe", "Dry dose", "Cup yield"]) {
        header.appendChild(tableCell(document, "th", name));
      }
      tableHead.appendChild(header);
      const rows = [...selected.items].sort((a, b) =>
        b.start_utc_us - a.start_utc_us || b.id.localeCompare(a.id));
      const pageSize = 8;
      state.tablePage = Math.max(0, Math.min(state.tablePage,
        Math.ceil(rows.length / pageSize) - 1));
      const visible = rows.slice(state.tablePage * pageSize,
        state.tablePage * pageSize + pageSize);
      for (const shot of visible) {
        const row = document.createElement("tr");
        const time = tableCell(document, "td",
          berlinTimeFormatter.format(new Date(shot.startMs)));
        time.appendChild(tableCell(document, "small", shot.recipe_id +
          " · rev " + shot.recipe_revision));
        row.appendChild(time);
        row.appendChild(tableCell(document, "td", shot.recipe_name));
        row.appendChild(tableCell(document, "td", shot.dryDoseG === null ?
          "—" : numberText(shot.dryDoseG) + " g"));
        row.appendChild(tableCell(document, "td", shot.yieldCg === null ?
          "—" : numberText(shot.yieldCg / 100) + " g"));
        tableBody.appendChild(row);
      }
      if (!rows.length) tableBody.appendChild(emptyTableRow(document,
        "No completed shots in this period.", 4));
      renderRowPager(rows.length, pageSize);
      tableFoot.hidden = true;
      return;
    }

    back.hidden = true;
    title.textContent = "By recipe";
    const header = document.createElement("tr");
    for (const name of ["Recipe", "Shots", "Coffee consumed", "Avg. cup yield"]) {
      header.appendChild(tableCell(document, "th", name));
    }
    tableHead.appendChild(header);
    const groups = new Map();
    for (const shot of items) {
      let group = groups.get(shot.recipe_id);
      if (!group) {
        group = {recipe_id: shot.recipe_id, recipe_name: shot.recipe_name,
          latest: shot.start_utc_us, items: []};
        groups.set(shot.recipe_id, group);
      }
      if (shot.start_utc_us > group.latest) {
        group.latest = shot.start_utc_us;
        group.recipe_name = shot.recipe_name;
      }
      group.items.push(shot);
    }
    const sorted = Array.from(groups.values()).sort((a, b) =>
      b.items.length - a.items.length ||
      a.recipe_name.localeCompare(b.recipe_name));
    for (const group of sorted) {
      const summary = summarizeStatistics(group.items);
      const row = document.createElement("tr");
      const nameCell = document.createElement("th");
      nameCell.scope = "row";
      nameCell.appendChild(tableCell(document, "span", group.recipe_name));
      nameCell.appendChild(tableCell(document, "small", group.recipe_id));
      row.appendChild(nameCell);
      row.appendChild(tableCell(document, "td", String(summary.count)));
      addCoverageCell(document, row, "td", doseText(summary),
        doseCoverageText(summary));
      addCoverageCell(document, row, "td", yieldText(summary),
        yieldCoverageText(summary));
      tableBody.appendChild(row);
    }
    if (!sorted.length) tableBody.appendChild(emptyTableRow(document,
      state.loaded ? "No completed shots in this period." :
        "Statistics will appear here after shots are available.", 4));
    const total = summarizeStatistics(items);
    const totalRow = document.createElement("tr");
    totalRow.appendChild(tableCell(document, "th", "Total"));
    totalRow.appendChild(tableCell(document, "td", String(total.count)));
    addCoverageCell(document, totalRow, "td", doseText(total),
      doseCoverageText(total));
    addCoverageCell(document, totalRow, "td", yieldText(total),
      yieldCoverageText(total));
    tableFoot.appendChild(totalRow);
    tableFoot.hidden = false;
    renderRowPager(0, 8);
  }

  function emptyTableRow(document, message, columns) {
    const row = document.createElement("tr");
    const cell = tableCell(document, "td", message);
    cell.colSpan = columns;
    row.appendChild(cell);
    return row;
  }

  function renderRowPager(count, pageSize) {
    const pager = byId("shot-statistics-row-pager");
    pager.hidden = !state.selectedBucket || count <= pageSize;
    const pages = Math.ceil(count / pageSize);
    byId("shot-statistics-row-previous").disabled = state.tablePage <= 0;
    byId("shot-statistics-row-next").disabled = state.tablePage + 1 >= pages;
    setText("shot-statistics-row-page", count ?
      (state.tablePage * pageSize + 1) + "–" +
        Math.min(count, (state.tablePage + 1) * pageSize) + " of " + count : "");
  }

  function render(items = filteredRows(), nowMs = now()) {
    const range = statisticsPeriodRange(state.period, nowMs);
    renderStatus();
    renderRecipeFilter(state.items);
    setText("shot-statistics-as-of", localDateLabel(range.todayDay,
      {day: "numeric", month: "short", year: "numeric"}));
    renderMetrics(items, range);
    const currentItems = items.filter(item =>
      item.dayOrdinal >= range.fromDay && item.dayOrdinal <= range.toDay &&
      item.start_utc_us < range.toUtcUs);
    renderChart(currentItems, range);
    renderTable(currentItems);
  }

  function validatePage(page, expectedSnapshot, fromUtcUs, toUtcUs) {
    if (!page || !Number.isSafeInteger(page.snapshot_rowid) ||
        page.snapshot_rowid < 0 || !Array.isArray(page.items) ||
        page.items.length > PAGE_SIZE ||
        (expectedSnapshot !== null &&
          page.snapshot_rowid !== expectedSnapshot)) {
      throw new Error("Controller returned an invalid statistics page.");
    }
    if (page.next_cursor !== null) {
      const cursor = page.next_cursor;
      if (!cursor || !Number.isSafeInteger(cursor.start_utc_us) ||
          cursor.start_utc_us < fromUtcUs || cursor.start_utc_us >= toUtcUs ||
          typeof cursor.id !== "string" || !cursor.id) {
        throw new Error("Controller returned an invalid statistics cursor.");
      }
    }
    return page;
  }

  async function loadRange(fromUtcUs, toUtcUs, {append = false,
    stopAtKnown = false} = {}) {
    if (!visible()) {
      pendingRefresh = true;
      return false;
    }
    if (!controller.connected) {
      state.error = "Connect to load shot statistics.";
      render();
      return false;
    }
    if (state.loading) {
      pendingRefresh = true;
      return false;
    }
    const sequence = ++state.sequence;
    const isCurrent = () => current(sequence);
    const existingIds = new Set(append ? state.items.map(item => item.id) : []);
    const itemsById = new Map(append ?
      state.items.map(item => [item.id, item]) : []);
    let snapshot = null, cursor = null, reachedKnown = false;
    state.loading = true;
    state.error = "";
    render();
    try {
      while (true) {
        if (!isCurrent()) return false;
        const page = validatePage(await runShotOperation("statistics", [
          fromUtcUs, toUtcUs, snapshot,
          cursor ? cursor.start_utc_us : null,
          cursor ? cursor.id : null, PAGE_SIZE,
        ], isCurrent), snapshot, fromUtcUs, toUtcUs);
        if (snapshot === null) snapshot = page.snapshot_rowid;
        for (const raw of page.items) {
          const shot = normalizeStatisticsShot(raw);
          if (!shot) throw new Error("Controller returned an invalid statistics item.");
          if (shot.start_utc_us < fromUtcUs || shot.start_utc_us >= toUtcUs) {
            throw new Error("Controller returned a shot outside the requested interval.");
          }
          const wasKnown = existingIds.has(shot.id);
          itemsById.set(shot.id, shot);
          if (stopAtKnown && wasKnown) reachedKnown = true;
        }
        if (stopAtKnown && reachedKnown) break;
        cursor = page.next_cursor;
        if (!cursor) break;
        if (page.items.length === 0) {
          throw new Error("Controller returned an empty statistics page with a cursor.");
        }
      }
      if (!isCurrent()) return false;
      state.items = Array.from(itemsById.values()).sort((a, b) =>
        b.start_utc_us - a.start_utc_us || b.id.localeCompare(a.id));
      state.snapshotRowid = snapshot;
      state.loaded = true;
      state.cacheFromUtcUs = Math.min(state.cacheFromUtcUs ?? fromUtcUs,
        fromUtcUs);
      state.cacheToUtcUs = Math.max(state.cacheToUtcUs ?? toUtcUs, toUtcUs);
      state.lastUpdatedMs = now();
      state.error = "";
      return true;
    } catch (error) {
      if (isCurrent()) state.error = error.message || "Shot statistics are unavailable.";
      return false;
    } finally {
      if (sequence === state.sequence) {
        state.loading = false;
        render();
        if (pendingRange && visible() && !state.error) {
          pendingRange = false;
          ensureViewRange();
        } else if (pendingRefresh && visible() && !state.error) {
          pendingRefresh = false;
          refreshLatest();
        }
      }
    }
  }

  async function ensureViewRange() {
    if (!active || !visible()) {
      pendingRange = true;
      return false;
    }
    if (state.loading) {
      pendingRange = true;
      return false;
    }
    const range = statisticsPeriodRange(state.period, now());
    const fromUtcUs = Math.min(range.fromUtcUs, range.monthStartUtcUs);
    const toUtcUs = range.toUtcUs;
    if (!state.loaded || state.cacheFromUtcUs === null ||
        state.cacheToUtcUs === null) {
      return loadRange(fromUtcUs, toUtcUs);
    }
    const missing = [];
    if (state.cacheFromUtcUs > fromUtcUs) {
      const end = Math.min(state.cacheFromUtcUs, toUtcUs);
      if (end > fromUtcUs) missing.push([fromUtcUs, end]);
    }
    if (state.cacheToUtcUs < toUtcUs) {
      const start = Math.max(state.cacheToUtcUs, fromUtcUs);
      if (toUtcUs > start) missing.push([start, toUtcUs]);
    }
    for (const [start, end] of missing) {
      if (!await loadRange(start, end, {append: true})) return false;
    }
    if (pendingRefresh && visible() && !state.error) {
      pendingRefresh = false;
      return refreshLatest();
    }
    return true;
  }

  async function refreshLatest() {
    if (!active) { pendingRefresh = true; return false; }
    if (!visible()) { pendingRefresh = true; return false; }
    if (state.loading) { pendingRefresh = true; return false; }
    if (!state.loaded) return ensureViewRange();
    const range = statisticsPeriodRange("month", now());
    return loadRange(range.monthStartUtcUs, range.toUtcUs,
      {append: true, stopAtKnown: true});
  }

  function scheduleMidnight() {
    if (midnightTimer !== null) cancel(midnightTimer);
    midnightTimer = null;
    if (!active) return;
    const currentMs = now(), currentDate = berlinDateParts(currentMs);
    const nextDate = addDays(currentDate, 1);
    const delayMs = Math.max(1, berlinMidnightUtcUs(nextDate.year,
      nextDate.month, nextDate.day) / 1000 - currentMs + 20);
    midnightTimer = schedule(() => {
      midnightTimer = null;
      if (!active) return;
      if (document.hidden) {
        pendingRefresh = true;
        scheduleMidnight();
        return;
      }
      const range = statisticsPeriodRange(state.period, now());
      if (state.monthKey !== range.monthKey) {
        const retentionStart = range.retentionFromUtcUs;
        state.items = state.items.filter(item =>
          item.start_utc_us >= retentionStart);
        state.cacheFromUtcUs = state.cacheFromUtcUs === null ? retentionStart :
          Math.max(state.cacheFromUtcUs, retentionStart);
        state.monthKey = range.monthKey;
      }
      state.dayKey = range.dayKey;
      render();
      refreshLatest();
      scheduleMidnight();
    }, delayMs);
  }

  function enter() {
    active = true;
    pendingRange = false;
    const range = statisticsPeriodRange(state.period, now());
    state.dayKey = range.dayKey;
    state.monthKey = range.monthKey;
    scheduleMidnight();
    if (!state.loaded) return ensureViewRange();
    render();
    return ensureViewRange();
  }

  function leave() {
    active = false;
    state.sequence++;
    state.loading = false;
    if (midnightTimer !== null) cancel(midnightTimer);
    midnightTimer = null;
  }

  function shotCompleted() {
    if (active) return refreshLatest();
    pendingRefresh = true;
    return Promise.resolve(false);
  }

  function onVisibilityChanged() {
    if (!active) return Promise.resolve(false);
    if (document.hidden) {
      if (state.loading) pendingRefresh = true;
      return Promise.resolve(false);
    }
    const range = statisticsPeriodRange(state.period, now());
    const dateChanged = state.dayKey !== range.dayKey ||
      state.monthKey !== range.monthKey;
    if (dateChanged) {
      if (state.monthKey !== range.monthKey && state.loaded) {
        state.items = state.items.filter(item =>
          item.start_utc_us >= range.retentionFromUtcUs);
        state.cacheFromUtcUs = state.cacheFromUtcUs === null ?
          range.retentionFromUtcUs : Math.max(state.cacheFromUtcUs,
            range.retentionFromUtcUs);
      }
      state.dayKey = range.dayKey;
      state.monthKey = range.monthKey;
    }
    if (dateChanged || pendingRefresh || pendingRange) {
      pendingRange = false;
      render();
      scheduleMidnight();
      return ensureViewRange();
    }
    return Promise.resolve(false);
  }

  byId("shot-statistics-recipe").addEventListener("change", event => {
    state.recipeId = event.target.value;
    state.chartBack = 0;
    state.selectedBucket = null;
    state.tablePage = 0;
    render();
  });
  byId("shot-statistics-period").addEventListener("change", event => {
    state.period = event.target.value;
    state.grain = ({today: "day", month: "week", seven: "day",
      thirty: "week", year: "month"})[state.period] || "week";
    state.chartBack = 0;
    state.selectedBucket = null;
    state.tablePage = 0;
    render();
    return ensureViewRange();
  });
  byId("shot-statistics-measure").addEventListener("change", event => {
    state.measure = event.target.value;
    render();
  });
  for (const button of ["day", "week", "month"]) {
    byId("shot-statistics-group-" + button).addEventListener("click", () => {
      state.grain = button;
      state.chartBack = 0;
      state.selectedBucket = null;
      state.tablePage = 0;
      render();
    });
  }
  byId("shot-statistics-chart-previous").addEventListener("click", () => {
    if (state.chartBack + 1 < Math.ceil(currentBins.length / currentPageSize)) {
      state.chartBack++;
      state.selectedBucket = null;
      render();
    }
  });
  byId("shot-statistics-chart-next").addEventListener("click", () => {
    if (state.chartBack > 0) {
      state.chartBack--;
      state.selectedBucket = null;
      render();
    }
  });
  byId("shot-statistics-detail-back").addEventListener("click", () => {
    state.selectedBucket = null;
    state.tablePage = 0;
    render();
  });
  byId("shot-statistics-row-previous").addEventListener("click", () => {
    if (state.tablePage > 0) { state.tablePage--; render(); }
  });
  byId("shot-statistics-row-next").addEventListener("click", () => {
    state.tablePage++; render();
  });
  byId("shot-statistics-retry").addEventListener("click", () => {
    state.error = "";
    if (state.loaded) refreshLatest();
    else ensureViewRange();
  });
  document.addEventListener("visibilitychange", onVisibilityChanged);

  return {enter, leave, shotCompleted, refreshLatest, render,
    onVisibilityChanged};
}
