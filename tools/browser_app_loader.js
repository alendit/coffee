"use strict";

const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const {spawnSync} = require("node:child_process");

const ROOT = path.resolve(__dirname, "..");
const tempDirectories = new Set();

process.on("exit", () => {
  for (const directory of tempDirectories) {
    fs.rmSync(directory, {recursive: true, force: true});
  }
});

function loadBrowserApp(pathOverride = null) {
  let source;
  let appPath;
  if (pathOverride) {
    appPath = path.resolve(pathOverride);
    source = fs.readFileSync(appPath);
  } else {
    const result = spawnSync(process.env.PYTHON || "python3",
      ["-B", "-m", "tools.browser_source", "--emit-app"], {
        cwd: ROOT, encoding: null, maxBuffer: 1024 * 1024,
      });
    if (result.status !== 0) {
      throw new Error("could not compose browser app: " +
        (result.stderr || Buffer.from("composer failed")).toString("utf8"));
    }
    source = result.stdout;
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), "coffee-browser-app-"));
    tempDirectories.add(directory);
    appPath = path.join(directory, "app.js");
    fs.writeFileSync(appPath, source);
  }
  return {exports: require(appPath), source: source.toString("utf8")};
}

function loadAnalysisWorker() {
  const result = spawnSync(process.env.PYTHON || "python3",
    ["-B", "-m", "tools.browser_source", "--emit-worker"], {
      cwd: ROOT, encoding: null, maxBuffer: 1024 * 1024,
    });
  if (result.status !== 0) {
    throw new Error("could not compose analysis Worker: " +
      (result.stderr || Buffer.from("composer failed")).toString("utf8"));
  }
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "coffee-analysis-worker-"));
  tempDirectories.add(directory);
  const workerPath = path.join(directory, "analysis-worker.js");
  fs.writeFileSync(workerPath, result.stdout);
  return require(workerPath);
}

module.exports = {loadBrowserApp, loadAnalysisWorker};
