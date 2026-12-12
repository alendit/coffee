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
    const {createShotInspector} = await import("/app-source/shot-inspector.js");
    const {recordedPhases} = await import("/app-source/shot-profile.js");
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
    inspect(shot, phases, 45, [
      ["Pressure", [[0, 0], [16.623, 6.474]], "bar", "blue", true],
      ["Pump request", [[15.571, 71], [16.647, 28], [17, null]], "%", "purple", true, true],
      ["Cup weight", [[0, 0], [16.589, .2]], "g", "teal", true],
    ]);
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
  await checkMonitor(page);
}

async function checkMonitor(page) {
  await page.evaluate(async () => {
    const {createTaskState, createTaskView} = await import("/app-source/task-view.js");
    const labels = new WeakMap();
    const {fillText} = CanvasRenderingContext2D.prototype;
    // Measure the actual painted ticks across a resize and a view change.
    // Equal canvas widths alone missed different tick grids on the phone.
    CanvasRenderingContext2D.prototype.fillText = function (text, x, y, ...args) {
      if (/^-?[\d.]+ s$/.test(text)) {
        const row = labels.get(this.canvas) || [];
        if (row.at(-1)?.[1] >= x) row.length = 0;
        row.push([text, x]);
        labels.set(this.canvas, row);
      }
      return fillText.call(this, text, x, y, ...args);
    };
    window.ticks = el => [...el.querySelectorAll(".shot-trace:not([hidden]) canvas")].map(c => labels.get(c));
    const noop = () => {};
    const render = createTaskView({document, byId: id => document.getElementById(id),
      taskState: createTaskState(), controller: {state: {}, connected: true},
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
      if (view === "brew") render({...task, view, active_stage: {
        index: 2, count: 4, target: 2.77, target_unit: "bar", pump: "pressure", fraction: .1451}});
      else if (view === "result") render({...task, view, stage_start_ms: [0,2599,15199,25399],
        trace_observed_span_s: 55.755, finishing_time: 2.75, total_duration_s: 48.4,
        yield_g: 35, timestamp: "12.12.2026 07:29 UTC"});
      else render({...task, view: "history", recipe: {name: "Victoria"}, stage_start_ms: undefined,
        preinfusion_enabled: view === "preinfusion", normal_brew_start_s: 2.2});
    };
  });
  const root = page.locator("#task-shot-inspector");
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
    if (view === "brew") {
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
