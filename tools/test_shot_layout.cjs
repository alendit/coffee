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
      axes: [...el.querySelectorAll(".shot-stage-strip, section:not([hidden]) .u-over")].map(node =>
        [node.getBoundingClientRect().left, node.clientWidth]),
      width: document.documentElement.scrollWidth,
    }));
    assert.equal(layout.width, width);
    assert.deepEqual(layout.clipped, []);
    assert.equal(layout.axes.length, 4);
    for (const bounds of layout.axes) assert.deepEqual(bounds, layout.axes[0]);
    await root.getByRole("button", {name: "Reset view"}).click();
  }
}

(async () => {
  const browser = await chromium.launch({channel: "chrome"});
  try {
    await check(await browser.newPage());
  } finally {
    await browser.close();
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
