import assert from "node:assert/strict";
import test from "node:test";
import { parseChannel, resolveServer } from "../out/channel.js";

function input(overrides = {}) {
    return {
        channel: "stable",
        explicitPath: "",
        stablePath: "freya-lsp",
        nightlyPath: "",
        args: ["--stdio"],
        platform: "linux",
        homeDir: "/home/dev",
        freyaHome: undefined,
        exists: () => false,
        ...overrides,
    };
}

test("stable channel launches the stable binary", () => {
    const selection = resolveServer(input());
    assert.equal(selection.command, "freya-lsp");
    assert.equal(selection.source, "stable");
    assert.deepEqual(selection.args, ["--stdio"]);
});

test("stable channel honours a custom stable path", () => {
    const selection = resolveServer(
        input({ stablePath: "/opt/freya/bin/freya-lsp" }));
    assert.equal(selection.command, "/opt/freya/bin/freya-lsp");
});

test("empty stable path falls back to freya-lsp on the PATH", () => {
    const selection = resolveServer(input({ stablePath: "  " }));
    assert.equal(selection.command, "freya-lsp");
});

test("explicit path overrides the nightly channel", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        explicitPath: "freya",
        args: ["lsp"],
        nightlyPath: "/opt/nightly/freya-lsp",
    }));
    assert.equal(selection.command, "freya");
    assert.equal(selection.source, "explicit");
    assert.deepEqual(selection.args, ["lsp"]);
});

test("nightly channel honours the nightly path setting", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        nightlyPath: "/opt/nightly/freya-lsp",
    }));
    assert.equal(selection.command, "/opt/nightly/freya-lsp");
    assert.equal(selection.source, "nightly-setting");
});

test("nightly channel finds the convention install", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        exists: (candidate) =>
            candidate === "/home/dev/.freya/nightly/bin/freya-lsp",
    }));
    assert.equal(
        selection.command, "/home/dev/.freya/nightly/bin/freya-lsp");
    assert.equal(selection.source, "nightly-install");
});

test("FREYA_HOME wins over the home convention", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        freyaHome: "/srv/freya",
        exists: () => true,
    }));
    assert.equal(selection.command, "/srv/freya/nightly/bin/freya-lsp");
});

test("nightly channel falls back to freya-lsp-nightly", () => {
    const selection = resolveServer(input({ channel: "nightly" }));
    assert.equal(selection.command, "freya-lsp-nightly");
    assert.equal(selection.source, "nightly-path");
});

test("windows convention install uses the .exe name", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        platform: "win32",
        homeDir: "C:\\Users\\dev",
        exists: (candidate) => candidate.endsWith("freya-lsp.exe"),
    }));
    assert.equal(
        selection.command,
        "C:\\Users\\dev\\.freya\\nightly\\bin\\freya-lsp.exe");
});

test("empty args default to --stdio", () => {
    const selection = resolveServer(input({ args: [] }));
    assert.deepEqual(selection.args, ["--stdio"]);
});

test("unknown channel values parse as stable", () => {
    assert.equal(parseChannel("nightly"), "nightly");
    assert.equal(parseChannel("stable"), "stable");
    assert.equal(parseChannel("beta"), "stable");
    assert.equal(parseChannel(""), "stable");
});
