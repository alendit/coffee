"use strict";

const fs = require("node:fs");
const acorn = require("./browser-minifier/node_modules/acorn");

const owner = process.argv[2] || "browser source";
const source = fs.readFileSync(0, "utf8");
try {
  const tree = acorn.parse(source, {
    ecmaVersion: "latest",
    sourceType: "module",
    allowHashBang: true,
  });
  const imports = [];
  for (const node of tree.body) {
    if (node.type === "ImportDeclaration" ||
        node.type === "ExportAllDeclaration" ||
        node.type === "ExportNamedDeclaration" && node.source) {
      imports.push(node.source.value);
    }
  }
  process.stdout.write(JSON.stringify(imports));
} catch (error) {
  process.stderr.write(owner + ": " + String(error.message || error) + "\n");
  process.exitCode = 1;
}
