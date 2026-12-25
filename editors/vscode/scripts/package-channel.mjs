#!/usr/bin/env node
/**
 * Package the extension for one release channel.
 *
 *   node scripts/package-channel.mjs stable
 *   node scripts/package-channel.mjs nightly [build]
 *
 * The stamped version comes from channel-version.mjs; the
 * committed package.json is never modified (--no-update-
 * package-json, --no-git-tag-version). Nightly packages carry
 * the Marketplace pre-release flag. The output is
 * freya-vscode-<channel>-<version>.vsix plus a CHECKSUMS.txt
 * holding its "<sha256>  <name>" line, in the extension
 * directory or $FREYA_VSIX_OUT_DIR. One checksum file per
 * release, the same convention as the Freya release
 * artifacts (packaging/checksums.sh).
 */
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { channelVersion, readBaseVersion } from "./channel-version.mjs";

const extensionDir = join(dirname(fileURLToPath(import.meta.url)), "..");
const [channel, build] = process.argv.slice(2);
if (channel !== "stable" && channel !== "nightly") {
    console.error(
        "usage: package-channel.mjs <stable|nightly> [build]");
    process.exit(2);
}

const version = channelVersion(
    readBaseVersion(), channel,
    build ?? process.env["FREYA_VSIX_BUILD"] ?? 1);
const outDir = resolve(
    process.env["FREYA_VSIX_OUT_DIR"] ?? extensionDir);
mkdirSync(outDir, { recursive: true });
const outFile = join(outDir, `freya-vscode-${channel}-${version}.vsix`);

const vsceBin = join(
    extensionDir, "node_modules", ".bin",
    process.platform === "win32" ? "vsce.cmd" : "vsce");
if (!existsSync(vsceBin)) {
    console.error(
        "vsce not found; run `npm ci` in editors/vscode first");
    process.exit(1);
}

const args = [
    "package",
    version,
    "--no-update-package-json",
    "--no-git-tag-version",
    "--out",
    outFile,
];
if (channel === "nightly") {
    args.push("--pre-release");
}
const result = spawnSync(vsceBin, args, {
    cwd: extensionDir,
    stdio: "inherit",
    shell: process.platform === "win32",
});
if (result.status !== 0) {
    process.exit(result.status ?? 1);
}

const digest = createHash("sha256")
    .update(readFileSync(outFile))
    .digest("hex");
writeFileSync(
    join(outDir, "CHECKSUMS.txt"),
    `${digest}  ${basename(outFile)}\n`);
console.log(`channel: ${channel}`);
console.log(`version: ${version}`);
console.log(`package: ${outFile}`);
console.log(`sha256:  ${digest}`);
