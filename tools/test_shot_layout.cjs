// Run with Playwright available on NODE_PATH. A DOM fake cannot detect the
// clipped flex-button labels that shipped in the first phone preview.
const assert = require("node:assert/strict");
const path = require("node:path");
const {chromium} = require("playwright");

async function check(page) {
  await page.route("http://dashboard.test/**", route => {
    const file = new URL(route.request().url()).pathname;
    if (file === "/app.js") return route.fulfill({body: ""});
    return route.fulfill({path: path.join(__dirname, "../web", file)});
  });
  await page.goto("http://dashboard.test/index.html");
  await page.evaluate(async () => {
    const {createShotInspector, shotTraces} = await import("/app-source/shot-inspector.js");
    const {recordedPhases} = await import("/app-source/shot-profile.js");
    const {createShotShareFile} = await import("/app-source/shot-sharing-trace.js");
    document.getElementById("shots-view").hidden = false;
    document.getElementById("stored-shot-body").hidden = false;
    const inspect = createShotInspector(document, document.getElementById("shot-inspector"));
    const shot = {
      id: "sixteen", start_monotonic_us: 1000000, recipe: {stage_count: 16, profile_kind: "stages"},
      stage_definitions: Array.from({length: 16}, () => ({name: "Pressurized soak with a long name"})),
      stage_trace: Array.from({length: 16}, (_, stage) => ({
        stage, elapsed_ms: stage === 0 ? 2 : stage * 3000, reason: "stage_exit", action: 1,
      })),
    };
    const phases = recordedPhases(shot, {end: 45, pumpStart: 0, preheat: false});
    inspect(shot, phases, 45, shotTraces({
      pressure: [[0, 0], [16.623, 6.474]],
      pump: [[15.571, 71], [16.647, 28], [17, null], [17.6, 0], [18, 0]],
      weight: [[0, 0], [16.589, .2]],
    }, 0x14));
    window.makeShare = () => createShotShareFile(document, shot.id, window,
      {overall: 4.5, sweetness: 3, acidity: 2, smoothness: 4, modifier: "milk",
        notes: "Tasting notes\n" + "Long review ".repeat(30)}, inspect.shareView(shot.id));
  });
  const root = page.locator("#shot-inspector");
  for (const width of [320, 390, 768, 1100]) {
    await page.setViewportSize({width, height: 844});
    await root.locator("summary").first().click();
    const choices = root.locator(".shot-stage-list button");
    assert.equal(await choices.count(), 17);
    assert.ok(await choices.evaluateAll(buttons => buttons.every(button =>
      button.clientHeight >= 42 && button.scrollWidth <= button.clientWidth + 1 &&
      button.scrollHeight <= button.clientHeight + 1)));
    const first = root.getByRole("button", {name: /1\/16 Pressurized.*0\.002 s/}).first();
    await first.click();
    assert.match(await root.locator("summary").first().innerText(), /1\/16 Pressurized.*0\.002 s/);
    const input = root.getByRole("spinbutton");
    await input.fill("16.650");
    await input.press("Enter");
    await input.blur();
    assert.deepEqual(await root.locator("output:visible").allTextContents(), ["6.474 bar", "28 %", "0.20 g"]);
    await root.getByRole("button", {name: "Zoom to stage"}).click();
    await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    const layout = await root.evaluate(el => ({
      clipped: [...el.querySelectorAll("button,summary,h3,small,output")].filter(node =>
        node.scrollWidth > node.clientWidth + 1).map(node => node.textContent),
      axes: [...el.querySelectorAll(".shot-stage-strip, .shot-trace:not([hidden]) .u-over")].map(node =>
        [node.getBoundingClientRect().left, node.clientWidth]),
      width: document.documentElement.scrollWidth,
    }));
    assert.equal(layout.width, width);
    assert.deepEqual(layout.clipped, []);
    assert.equal(layout.axes.length, 4);
    for (const bounds of layout.axes) assert.deepEqual(bounds, layout.axes[0]);
    await root.getByRole("button", {name: "Reset view"}).click();
  }
  await checkExport(page, root);
  await checkRecoveredHistory(page);
  await checkMonitor(page);
}

// Recovery may have committed the observations but no stop record. Exercise
// the same interrupted timeline as the CoreS3 history navigation test.
async function checkRecoveredHistory(page) {
  const result = await page.evaluate(async () => {
    const {createRecordingDetails} = await import("/app-source/recording-details.js");
    const byId = id => document.getElementById(id);
    const renderer = createRecordingDetails({document, byId,
      graphSettings: {state: () => ({mask: 31})}, shotScaleCaptureOpen: () => false,
      setIfChanged: (el, k, v) => { el[k] = v; },
      setAttributeIfChanged: (el, k, v) => el.setAttribute(k, v)});
    const shot = {id: "recovered", status: "interrupted", start_monotonic_us: 6000000,
      requested_monotonic_us: 1000000, end_monotonic_us: null, last_weight_delta_cg: 132,
      recipe: {profile_kind: "stages", stage_count: 4},
      stage_definitions: ["Fill", "Fill", "Ramp", "Skipped"].map(name => ({name})),
      stage_trace: [{stage: 0, elapsed_ms: 0, reason: "entered"},
        {stage: 0, elapsed_ms: 1, reason: "pump_on"},
        {stage: 0, elapsed_ms: 2, reason: "stage_exit", action: 1},
        {stage: 1, elapsed_ms: 9500, reason: "stage_exit", action: 1}]};
    // Lost readings can include the quality event itself. A straight line
    // from an empty cup to the final weight would fabricate the extraction.
    const times = [6500000, 52000000];
    renderer.renderStoredShot(shot, {items: [
      {interval_start_us: 6000000, interval_end_us: 6500000, pump_strength_percent: 71,
        temperature_mean_c: 93, heat_percent: 50},
      {interval_start_us: 50500000, interval_end_us: 51000000, pump_strength_percent: 0,
        temperature_mean_c: 94, heat_percent: 60}],
      eof: true}, {items: times.map((received_us, i) => ({received_us, kind: "sample",
        weight_cg: i * 3272, reported_flow_cg_s: i * 115})), eof: true},
      {items: times.map(received_us => ({received_us, kind: "sample", pressure_valid: true,
        has_filtered_pressure: true, filtered_pressure_millibar: 6500})), eof: true});
    for (const toggle of byId("shot-inspector").querySelectorAll(".shot-traces input"))
      if (!toggle.checked) toggle.click();
    const view = renderer.shareView(shot.id);
    for (const plot of view.plots) {
      const [x, y] = plot.series[0].values;
      if (!y.some((v, i) => v === null && x[i] > 5.5 && x[i] < 49.5) ||
          !Number.isFinite(y[0]) || !Number.isFinite(y.at(-1)))
        throw new Error("Missing gap or lost endpoint in " + plot.title);
    }
    return {duration: byId("shot-duration").textContent, partial: byId("shot-yield-label").textContent,
      traces: view.plots.length,
      interrupted: view.interrupted, end: view.max, phases: view.phases.map(p => [p.label, p.start, p.end])};
  });
  assert.deepEqual(result, {duration: "Interrupted", partial: "Last recorded yield",
    traces: 6,
    interrupted: true, end: 51, phases: [["Preheat", 0, 5], ["1/4 Fill", 5, 5.002],
      ["2/4 Fill", 5.002, 14.5], ["3/4 Ramp", 14.5, 14.5], ["Unobserved", 14.5, 51]]});
}

// Decode the actual PNG. The original exporter kept drawing collapsed
// combined charts even after zooming or revealing a new trace.
async function checkExport(page, root) {
  const capture = () => page.evaluate(async () => {
    const labels = [];
    const plots = [];
    let pumpRow = false, firstGrid = Infinity, lastGrid = 0;
    const proto = CanvasRenderingContext2D.prototype, draw = proto.fillText, rect = proto.rect;
    let file;
    try {
      // Use the export's own trace clips to locate the plot pixels.
      proto.rect = function (x, y, w, h) {
        const {a, d} = this.getTransform();
        if (labels.includes("Shot profile")) plots.push([x * a, y * d, w * a]);
        return rect.call(this, x, y, w, h);
      };
      proto.fillText = function (text, x, y, ...args) {
        const w = this.measureText(text).width;
        const left = x - (this.textAlign === "center" ? w / 2 : this.textAlign === "right" ? w : 0);
        const {a, d} = this.getTransform();
        if (left < 0 || (left + w) * a > this.canvas.width || y * d >= this.canvas.height)
          throw Error("Clipped export text: " + text);
        if (text.includes(" · ")) pumpRow = text === "Pump request · %";
        if (pumpRow && /^\d+$/.test(text)) {
          firstGrid = Math.min(firstGrid, y * d);
          lastGrid = Math.max(lastGrid, (y + this.measureText(text).fontBoundingBoxDescent) * d);
        }
        labels.push(text);
        return draw.call(this, text, x, y, ...args);
      };
      file = window.makeShare();
    } finally { proto.fillText = draw; proto.rect = rect; }
    const bitmap = await createImageBitmap(file);
    const {width, height} = bitmap;
    const ctx = new OffscreenCanvas(width, height).getContext("2d");
    ctx.drawImage(bitmap, 0, 0);
    bitmap.close();
    const pixels = lastGrid ? ctx.getImageData(0, firstGrid, width, lastGrid - firstGrid).data : [];
    // The exported pump line must use the same ink as its on-screen value.
    const reading = [...document.querySelectorAll("#shot-inspector .shot-trace")]
      .find(row => row.querySelector("h3").textContent.startsWith("Pump request")).querySelector("output");
    const [r, g, b] = getComputedStyle(reading).color.match(/\d+/g).map(Number);
    const pump = new Uint8Array(width);
    for (let i = 0; i < pixels.length; i += 4) {
      if (pixels[i] === r && pixels[i + 1] === g && pixels[i + 2] === b) pump[(i / 4) % width] = 1;
    }
    const runs = pump.join("").match(/1{10,}/g)?.map(run => run.length) || [];
    // Sample the dominant paint near each stage midpoint, avoiding the
    // trace, grid and cursor. The first 2 ms only fit on the strip.
    const strip = [...document.querySelectorAll("#shot-inspector .shot-stage-strip button")];
    const inks = strip.map(button =>
      getComputedStyle(button, "::before").backgroundColor.match(/\d+/g).map(Number));
    const count = strip.length === 1 ? 1 : 15;
    function bands(context, left, top, span) {
      return Array.from({length: count}, (_, i) => {
        const x = left + span * (i + .5) / count;
        const block = context.getImageData(x - 4, top + 8, 8, 60).data;
        const colors = new Map();
        for (let j = 0; j < block.length; j += 4) {
          const rgb = block.slice(j, j + 3).join();
          colors.set(rgb, (colors.get(rgb) || 0) + 1);
        }
        return [...colors].sort((a, b) => b[1] - a[1])[0][0].split(",").map(Number);
      });
    }
    const charts = [...document.querySelectorAll("#shot-inspector .shot-trace:not([hidden]) .time-chart")];
    const screen = charts.map(({chart}) => {
      const {canvas} = chart.ctx;
      const copy = new OffscreenCanvas(canvas.width, canvas.height).getContext("2d");
      copy.fillStyle = "white";
      copy.fillRect(0, 0, canvas.width, canvas.height);
      copy.drawImage(canvas, 0, 0);
      return bands(copy, chart.bbox.left, chart.bbox.top, chart.bbox.width);
    });
    const exported = plots.map(bounds => bands(ctx, ...bounds));
    return {name: file.name, type: file.type, width, height, labels, runs, inks, screen, exported};
  });
  function checkBands(view) {
    assert.equal(view.screen.length, view.exported.length);
    const reference = view.screen[0];
    for (const plot of [...view.screen, ...view.exported])
      plot.forEach((rgb, i) => assert.ok(rgb.every((value, c) => Math.abs(value - reference[i][c]) <= 2),
        "stage " + i + " color mismatch " + rgb + " vs " + reference[i]));
    return reference;
  }
  await page.evaluate(() => {
    document.getElementById("stored-shot-detail").textContent = "Long recipe ".repeat(8);
    document.getElementById("shot-temperature-range").textContent = "100.0–140.8 °C";
  });
  const overview = await capture();
  assert.equal(overview.type, "image/png");
  assert.equal(overview.name, "victoria-shot-sixteen.png");
  assert.equal(overview.width, 1080);
  assert.ok(overview.labels.includes("Tasting notes") && overview.labels.includes("4.5 / 5"));
  assert.equal(overview.labels.filter(t => /^\d+\/16 /.test(t)).length, 16);
  assert.equal(overview.runs.length, 0);
  assert.equal(new Set(overview.inks.map(String)).size, 6);
  assert.deepEqual(overview.inks.slice(6), overview.inks.slice(0, -6));
  const normal = checkBands(overview);
  assert.equal(new Set(normal.map(String)).size, 6);
  assert.deepEqual(normal.slice(6), normal.slice(0, -6));
  // The strongest and weakest channels of each tint follow its segment.
  const hue = rgb => [rgb.indexOf(Math.max(...rgb)), rgb.indexOf(Math.min(...rgb))];
  assert.deepEqual(normal.map(hue), overview.inks.slice(1).map(hue));
  await root.locator(".shot-stage-strip button").nth(6).click();
  const selected = await capture();
  assert.deepEqual(selected.inks, overview.inks);
  const focused = checkBands(selected);
  assert.deepEqual(focused.filter((_, i) => i !== 5), normal.filter((_, i) => i !== 5));
  assert.ok(focused[5].every((v, i) => v < normal[5][i]));
  await root.getByRole("button", {name: "Zoom to stage"}).click();
  const input = root.getByRole("spinbutton");
  await input.fill("16.650");
  await input.press("Enter");
  const zoom = await capture();
  assert.deepEqual(zoom.inks, [overview.inks[6]]);
  assert.deepEqual(checkBands(zoom), [focused[5]]);
  assert.equal(zoom.runs.length, 2, "the zero request and preceding run must be separated by a gap");
  assert.ok(zoom.labels.some(t => t.startsWith("7/16 ")));
  for (const label of ["Cursor 16.650 s", "6.474 bar", "at 16.623 s", "28 %", "at 16.647 s"])
    assert.ok(zoom.labels.includes(label), label);
  await page.setViewportSize({width: 320, height: 740});
  await input.blur();
  assert.deepEqual(await capture(), zoom);
}

async function checkMonitor(page) {
  await page.evaluate(async () => {
    const {createTaskState, createTaskView} = await import("/app-source/task-view.js");
    const labels = new WeakMap();
    const {fillText} = CanvasRenderingContext2D.prototype;
    // Measure the actual painted ticks across a resize and a view change.
    // Equal canvas widths alone missed different tick grids on the phone.
    CanvasRenderingContext2D.prototype.fillText = function (text, x, y, ...args) {
      if (text === "Now" || /^-?[\d.]+ s$/.test(text)) {
        const row = labels.get(this.canvas) || [];
        if (row.at(-1)?.[1] >= x) row.length = 0;
        row.push([text, x]);
        labels.set(this.canvas, row);
      }
      return fillText.call(this, text, x, y, ...args);
    };
    window.ticks = el => [...el.querySelectorAll(".shot-trace:not([hidden]) canvas")].map(c => labels.get(c));
    window.thermalTicks = el => labels.get(el.querySelector("canvas"));
    const noop = () => {};
    const machine = {effective_target_temperature_c: 92,
      temperature_graph_60s: [91, 92, 93], heater_graph_60s: [41, 32, 0]};
    const render = createTaskView({document, byId: id => document.getElementById(id),
      taskState: createTaskState(), controller: {state: {machine}, connected: true},
      powerState: {}, pumpState: {}, graphSettings: {state: () => ({mask: 31})},
      setIfChanged: (el, k, v) => { if (el[k] !== v) el[k] = v; },
      setAttributeIfChanged: (el, k, v) => el.setAttribute(k, v),
      observeRecipeTask: noop, renderGraphSettings: noop, renderOutputStop: noop,
      renderPumpStrength: noop, renderTargetFlow: noop, monotonicNow: () => performance.now(),
      recipeDetail: async (id, revision) => ({id, revision, profile: {definition: {
        stages: ["Soak", "Soak", revision === 1 ? "Ramp to 9 bar" : "Edited", "Yield"].map(name => ({name})),
      }}}),
    }).renderTaskView;
    const task = {recipe: {name: "Cremina", profile_kind: "stages", id: "c", revision: 1, stage_count: 4},
      shot_id: "one", pump_start_s: 4.605, trace_observed_span_s: 21.255,
      total_duration_s: 16.65, stage_start_ms: [0, 2599, 15199],
      chart_trace: {schema: "coffee-task-trace-v1", target_s: 60, bins: 76,
        units: ["deci_c", "percent", "centi_g_s", "percent", "decibar", "half_g", "target_decibar"],
        rows: Array.from({length: 76}, (_, i) =>
          [920, 30, 0, i === 24 ? 0 : i === 25 ? 254 : 28, 65, 1, i < 37 ? 28 : 255])}};
    window.display = view => {
      if (view === "ready" || view === "steam") {
        const steam = view === "steam";
        machine.effective_target_temperature_c = steam ? 136 : 92;
        render({view: "ready", temperature_c: 93, temperature_fresh: true,
          steam_mode_known: true, steam_mode: steam, timer_state: "ready", heater_percent: 0,
          target_temperature_c: machine.effective_target_temperature_c, recipe: task.recipe});
      } else if (view === "brew") render({...task, view, active_stage: {
        index: 2, count: 4, target: 2.77, target_unit: "bar", pump: "pressure", fraction: .1451}});
      else if (view === "result") render({...task, view, stage_start_ms: [0,2599,15199,25399],
        trace_observed_span_s: 55.755, finishing_time: 2.75, total_duration_s: 48.4,
        yield_g: 35, timestamp: "12.12.2026 07:29 UTC"});
      else render({...task, view: "history", recipe: {name: "Victoria"}, stage_start_ms: undefined,
        preinfusion_enabled: view === "preinfusion", normal_brew_start_s: 2.2});
    };
  });
  const root = page.locator("#task-shot-inspector");
  const ready = page.locator("#live-chart");
  const styles = host => host.evaluate(el => el.chart.series.slice(1).map(series => ({
    width: series.width, dash: series.dash, stroke: series.stroke(el.chart),
  })));
  await page.setViewportSize({width: 1100, height: 844});
  await page.evaluate(() => window.display("ready"));
  const thermal = await styles(ready);
  await page.evaluate(() => window.display("steam"));
  assert.deepEqual(await styles(ready), thermal);
  await page.setViewportSize({width: 320, height: 740});
  await page.waitForFunction(() => {
    const host = document.getElementById("live-chart");
    return host.chart.width === host.clientWidth && window.thermalTicks(host)?.length === 3;
  });
  const warmup = await ready.evaluate(el => ({
    ticks: window.thermalTicks(el).map(([text]) => text),
    width: el.querySelector(".u-over").clientWidth,
    min: el.chart.scales.y.min, max: el.chart.scales.y.max,
  }));
  assert.deepEqual(warmup.ticks, ["-60 s", "-30 s", "Now"]);
  assert.ok(warmup.width >= 150 && warmup.min < 91 && warmup.max > 136,
    "show the measured warm-up and steam target together on a narrow phone");
  const lastReadyData = await ready.evaluate(el => el.chart.data);
  let recipeColors;
  for (const [view, width] of [["brew", 1100], ["result", 390], ["preinfusion", 320], ["simple", 768]]) {
    await page.setViewportSize({width, height: 844});
    await page.evaluate(view => window.display(view), view);
    await page.waitForFunction(() => {
      const el = document.getElementById("task-shot-inspector");
      const strip = el.querySelector(".shot-stage-strip").clientWidth;
      return [...el.querySelectorAll(".shot-trace:not([hidden]) .u-over")].every(area =>
        area.clientWidth === strip);
    });
    const ticks = await root.evaluate(el => window.ticks(el));
    assert.ok(ticks[0]?.length >= 2, JSON.stringify(ticks));
    for (const row of ticks) assert.deepEqual(row, ticks[0]);
    const stages = root.locator(".shot-stage-strip button");
    const colors = await stages.evaluateAll(nodes => nodes.map(n => getComputedStyle(n, "::before").backgroundColor));
    if (view === "brew") {
      recipeColors = colors;
      const progress = await root.locator(".live-stage-progress span").evaluateAll(nodes =>
        nodes.map(n => getComputedStyle(n).color));
      assert.deepEqual(progress.slice(0, 3), colors.slice(1));
    } else {
      // Loading stays gold. A simple brew starts at slot zero unless
      // preinfusion used it, and recorded custom stages keep their slots.
      const shared = Math.min(colors.length, recipeColors.length);
      assert.deepEqual(colors.slice(0, shared), recipeColors.slice(0, shared));
    }
    assert.deepEqual(await ready.evaluate(el => el.chart.data), lastReadyData,
      "the thermal chart must not redraw hidden shot data");
    if (view === "brew") {
      const pressure = await styles(root.locator(".shot-trace .time-chart").first());
      assert.equal(pressure[0].width, thermal[0].width);
      assert.deepEqual(pressure[1], thermal.at(-1), "one target style in both charts");
      assert.match(await root.locator(".live-stage").innerText(), /Ramp to 9 bar.*3\/4.*15%.*2.77 bar/);
      await stages.nth(3).click();
      const input = root.getByRole("spinbutton");
      for (const [time, pump] of [["15.395", "0 %"], ["16.195", "—"], ["16.650", "28 %"]]) {
        await input.fill(time);
        await input.press("Enter");
        assert.equal(await root.locator("output:visible").nth(1).textContent(), pump);
      }
      assert.match(await root.locator(".trace-note").first().innerText(), /Pressure target 2.8 bar/);
      await input.blur();
      await root.locator(".shot-stage-menu summary").click();
      await root.getByRole("button", {name: "All stages"}).click();
      await root.getByText("More traces", {exact: true}).click();
      for (const [label, expected] of [["Temperature", thermal[0]], ["Heater request", thermal[1]]]) {
        const checkbox = root.getByRole("checkbox", {name: label});
        await checkbox.check();
        const host = root.locator(".shot-trace").filter({hasText: label}).locator(".time-chart");
        assert.deepEqual((await styles(host))[0], expected, label);
        await checkbox.uncheck();
      }
      await root.getByText("More traces", {exact: true}).click();
    } else if (view === "result") {
      assert.equal(await stages.count(), 6);
      assert.match(await stages.nth(3).getAttribute("aria-label"), /Ramp to 9 bar.*10.200 s/);
      assert.match(await page.locator("#task-chart-heading").innerText(), /35.0 g/);
    } else {
      assert.equal(await stages.count(), view === "simple" ? 2 : 3);
      assert.match(await stages.last().getAttribute("aria-label"), /Brewing/);
    }
  }
}

(async () => {
  const browser = await chromium.launch({channel: "chrome"});
  try {
    const page = await browser.newPage();
    page.setDefaultTimeout(5000);
    await check(page);
  } finally {
    await browser.close();
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
