"use strict";

const path = require("node:path");
const esbuild = require("./browser-minifier/node_modules/esbuild");

async function main() {
  const entry = process.argv[2];
  if (!entry) throw new Error("browser entry path is required");
  const projectRoot = path.dirname(entry);
  const sourceRefs = JSON.parse(process.env.COFFEE_APP_SOURCE_REFS || "[]");
  const result = await esbuild.build({
    absWorkingDir: projectRoot,
    entryPoints: [path.basename(entry)],
    bundle: true,
    format: "cjs",
    platform: "browser",
    target: ["es2020"],
    write: false,
    logLevel: "silent",
    plugins: [{
      name: "coffee-app-source-refs",
      setup(build) {
        build.onResolve({filter: /^coffee:app-source-refs$/}, () => ({
          path: "app-source-refs", namespace: "coffee",
        }));
        build.onLoad({filter: /.*/, namespace: "coffee"}, () => ({
          contents: "export const APP_SOURCE_REFS = Object.freeze(" +
            JSON.stringify(sourceRefs) + ");",
          loader: "js",
        }));
      },
    }],
  });
  if (!result.outputFiles || result.outputFiles.length !== 1) {
    throw new Error("browser bundler did not produce one app asset");
  }
  const commonjs = result.outputFiles[0].text;
  process.stdout.write(
    "(function(module, exports) {\n" + commonjs + "\n})(" +
    "typeof module === 'object' && module && module.exports ? module : {exports: {}}," +
    "typeof module === 'object' && module && module.exports ? module.exports : {});\n");
}

main().catch(error => {
  process.stderr.write(String(error && error.stack || error) + "\n");
  process.exitCode = 1;
});
