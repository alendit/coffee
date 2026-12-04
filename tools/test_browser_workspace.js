"use strict";

const assert = require("node:assert/strict");
const {loadAnalysisWorker, loadBrowserApp} = require("./browser_app_loader");
const {makeAnalyzer, createWorkerDispatcher} = loadAnalysisWorker();
const {APP_SOURCE_REFS, createBrowserWorkspace, createControllerState,
  createWorkspaceState} = loadBrowserApp().exports;

async function testPublishedSources(worker) {
  const refs = worker.root.describe().source_refs;
  const authored = refs.filter(ref => ref.startsWith("app-source/"));
  assert.deepEqual(authored, APP_SOURCE_REFS);
  assert.equal(new Set(authored).size, authored.length);
  const sourceRef = authored[0];
  const previousFetch = global.fetch;
  let fetched = null;
  try {
    global.fetch = async reference => {
      fetched = reference;
      return {ok: true, async text() { return "0123456789".repeat(30); }};
    };
    const page = await worker.root.source(sourceRef, 3, 999);
    assert.equal(fetched, sourceRef);
    assert.equal(page.source_ref, sourceRef);
    assert.equal(page.offset, 3);
    assert.equal(page.text, ("0123456789".repeat(30)).slice(3, 259));
    assert.equal(page.next_offset, 259);
    assert.equal(page.has_more, true);
    assert.match(page.revision, /^[0-9a-f]{8}$/);
    await assert.rejects(worker.root.source("../app.js", 0, 256),
      /Source reference is not published/);
    global.fetch = async () => ({ok: true,
      async text() { return "x".repeat(65537); }});
    await assert.rejects(worker.root.source(sourceRef, 0, 256),
      /Workspace source limit exceeded/);
  } finally {
    global.fetch = previousFetch;
  }
}

async function main() {
  const replies = [];
  const dispatch = createWorkerDispatcher(makeAnalyzer(), value => replies.push(value));
  const slow = dispatch({type: "workspace.execute", workspace_request_id: "serial:1",
    request_id: 1, worker_request_id: 1,
    code: "workspace.order = []; new Promise(resolve => setTimeout(() => { workspace.order.push('late'); resolve('done'); }, 25))"});
  const next = dispatch({type: "workspace.execute", workspace_request_id: "serial:2",
    request_id: 2, worker_request_id: 2,
    code: "workspace.order.push('second'); workspace.order.join(',')"});
  await Promise.all([slow, next]);
  assert.equal(JSON.parse(replies[1].value), "late,second",
    "asynchronous code jobs retain one ordered shared namespace");

  const analyzer = makeAnalyzer();
  const worker = analyzer.workspace;
  await testPublishedSources(worker);
  const seed = await worker.execute({workspace_request_id: "browser-test:1",
    code: "counter = 40; workspace.print('ready')"});
  assert.equal(seed.status, "ok");
  assert.equal(seed.output, "ready\n");
  const value = await worker.execute({workspace_request_id: "browser-test:2",
    code: "counter + 2"});
  assert.equal(value.value, "42");
  assert.ok(value.handle);
  assert.equal(worker.inspect(value.handle, 32).value, "42");
  assert.equal(worker.reconcile("browser-test:1", worker.root.runtime_id).status,
    "recorded");

  const fakeElements = new Map();
  const element = () => ({textContent: ""});
  fakeElements.set("workspace-presentation-title", element());
  fakeElements.set("workspace-presentation-value", element());
  fakeElements.set("workspace-agent-selection", element());
  fakeElements.set("apply-agent-selection", element());
  const document = {getElementById(id) { return fakeElements.get(id); }};
  const controller = createControllerState();
  controller.state = {machine: {temperature_c: 93}};
  const workspaceState = createWorkspaceState();
  workspaceState.analysis = {shots: [1, 2]};
  workspaceState.selectedShot = 0;
  const adapter = createBrowserWorkspace({
    request(message) {
      if (message.type === "workspace.update") return Promise.resolve(worker.update(message));
      if (message.type === "workspace.execute") return worker.execute(message);
      if (message.type === "workspace.inspect") return Promise.resolve(
        worker.inspect(message.handle, message.max_chars));
      throw new Error("unexpected worker message " + message.type);
    },
  }, controller, workspaceState, document, APP_SOURCE_REFS, () => {});
  assert.deepEqual(adapter.describe().source_refs, worker.root.describe().source_refs,
    "the browser and Worker workspaces publish the same source inventory");
  const session = adapter.openSession();
  const presentation = await adapter.execute(session.session_id,
    "workspace.selection.select_agent(1); workspace.presentation.present({shot: 2}, 'Agent selection')",
    adapter.runtime_id, "browser-test:3");
  assert.equal(presentation.status, "ok");
  assert.equal(workspaceState.selectedShot, 0,
    "agent presentation leaves user selection intact");
  assert.equal(fakeElements.get("workspace-presentation-title").textContent,
    "Agent selection");
  assert.equal(fakeElements.get("workspace-agent-selection").textContent,
    "Agent selection: shot 2");
  assert.match(fakeElements.get("workspace-presentation-value").textContent, /shot/);
  await adapter.applyAgentSelection();
  assert.equal(workspaceState.selectedShot, 1,
    "the user adopts an agent selection only after the explicit handoff");
  assert.equal(adapter.reconcile("browser-test:3", adapter.runtime_id).status, "recorded");
  assert.equal(adapter.closeSession(session.session_id).effects_undone, false);
  console.log("PASS browser Worker code mode, shared values, result handles, reconciliation, and separate presentation state");
}

main().catch(error => { console.error(error); process.exitCode = 1; });
