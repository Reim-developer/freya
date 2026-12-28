import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import { access, readFile } from "node:fs/promises";
import test from "node:test";
import { promisify } from "node:util";

const execFileAsync = promisify(execFile);
const packageRoot = new URL("../", import.meta.url);

async function readJson(relative) {
  return JSON.parse(
    await readFile(new URL(relative, packageRoot), "utf8"),
  );
}

test("package metadata is publish-ready", async () => {
  const pkg = await readJson("package.json");
  assert.equal(pkg.name, "freya-shiki-grammar");
  assert.equal(pkg.private, undefined);
  assert.equal(pkg.license, "Apache-2.0");
  assert.equal(pkg.repository.directory, "editors/shiki");
  assert.match(pkg.repository.url, /Reim-developer\/freya/);
  assert.ok(pkg.description.length > 0);
  assert.ok(pkg.keywords.includes("shiki"));
  // Every export target must exist on disk.
  const targets = [
    pkg.main,
    pkg.types,
    ...Object.values(pkg.exports).flatMap((entry) =>
      typeof entry === "string" ? [entry] : Object.values(entry),
    ),
  ];
  for (const target of targets) {
    await access(new URL(target, packageRoot));
  }
});

test("package version follows the Freya version", async () => {
  const pkg = await readJson("package.json");
  const header = await readFile(
    new URL("../../include/Freya.h", packageRoot),
    "utf8",
  );
  const part = (name) =>
    header.match(new RegExp(`#define FREYA_VERSION_${name} (\\d+)`))[1];
  const freyaVersion =
    `${part("MAJOR")}.${part("MINOR")}.${part("PATCH")}`;
  assert.equal(pkg.version, freyaVersion);
});

test("npm pack ships exactly the published file set", async () => {
  // Spawn npm through its CLI entry point so this also works
  // on Windows, where npm is a .cmd shim.
  const npmCli = process.env.npm_execpath;
  const command = npmCli ? process.execPath : "npm";
  const args = npmCli
    ? [npmCli, "pack", "--dry-run", "--json"]
    : ["pack", "--dry-run", "--json"];
  const { stdout } = await execFileAsync(command, args, {
    cwd: packageRoot,
  });
  const [packed] = JSON.parse(stdout);
  const shipped = packed.files.map((file) => file.path).sort();
  assert.deepEqual(shipped, [
    "LICENSE",
    "NOTICE",
    "README.md",
    "freya.tmLanguage.json",
    "grammar.d.ts",
    "index.d.ts",
    "index.mjs",
    "mdbook-preprocessor.mjs",
    "package.json",
  ]);
});
