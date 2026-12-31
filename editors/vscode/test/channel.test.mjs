import assert from "node:assert/strict";
import test from "node:test";
import {
    defaultChannelForVersion,
    effectiveChannel,
    parseChannel,
    resolveServer,
} from "../out/channel.js";

function input(overrides = {}) {
    return {
        channel: "stable",
        extensionVersion: "0.2.0",
        explicitPath: "",
        stablePath: "",
        nightlyPath: "",
        args: ["--stdio"],
        argsExplicit: false,
        platform: "linux",
        homeDir: "/home/dev",
        freyaHome: undefined,
        pathEnv: "/opt/tools/bin:/home/dev/bin",
        localAppData: undefined,
        programFiles: undefined,
        isFile: () => false,
        ...overrides,
    };
}

function existing(...candidates) {
    const files = new Set(candidates);
    return (candidate) => files.has(candidate);
}

function assertFound(selection, command, source) {
    assert.equal(selection.ok, true);
    assert.equal(selection.command, command);
    assert.equal(selection.source, source);
    // A resolved command is always a verified location,
    // never a bare name handed to the spawner.
    assert.ok(
        selection.command.includes("/") ||
        selection.command.includes("\\"),
        `command is not a path: ${selection.command}`);
}

test("explicit path is verified and wins over every later step", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        explicitPath: "/opt/mine/freya-lsp",
        nightlyPath: "/opt/nightly/freya-lsp",
        isFile: existing(
            "/opt/mine/freya-lsp",
            "/opt/nightly/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp",
            "/usr/local/bin/freya-lsp"),
    }));
    assertFound(selection, "/opt/mine/freya-lsp", "explicit");
    assert.deepEqual(selection.args, ["--stdio"]);
    assert.deepEqual(selection.searched, []);
});

test("explicit bare name is searched on the PATH", () => {
    const selection = resolveServer(input({
        explicitPath: "my-lsp",
        isFile: existing("/home/dev/bin/my-lsp"),
    }));
    assertFound(selection, "/home/dev/bin/my-lsp", "explicit");
    assert.deepEqual(selection.searched, ["/opt/tools/bin/my-lsp"]);
});

test("explicit relative path is verified as written", () => {
    const selection = resolveServer(input({
        explicitPath: "./bin/freya-lsp",
        isFile: existing("./bin/freya-lsp"),
    }));
    assertFound(selection, "./bin/freya-lsp", "explicit");
});


test("missing explicit path fails instead of using the channel path", () => {
    const selection = resolveServer(input({
        explicitPath: "/opt/mine/freya-lsp",
        stablePath: "/opt/stable/freya-lsp",
        isFile: existing(
            "/opt/stable/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp",
            "/usr/local/bin/freya-lsp"),
    }));
    assert.equal(selection.ok, false);
    assert.deepEqual(selection.invalidSetting, {
        setting: "freya.server.path",
        value: "/opt/mine/freya-lsp",
    });
    // Nothing behind the explicit path was searched.
    assert.deepEqual(selection.searched, ["/opt/mine/freya-lsp"]);
});


test("missing explicit bare name fails instead of using discovery", () => {
    const selection = resolveServer(input({
        explicitPath: "no-such-lsp",
        isFile: existing("/home/dev/bin/freya-lsp"),
    }));
    assert.equal(selection.ok, false);
    assert.deepEqual(selection.invalidSetting, {
        setting: "freya.server.path",
        value: "no-such-lsp",
    });
    assert.deepEqual(selection.searched, [
        "/opt/tools/bin/no-such-lsp",
        "/home/dev/bin/no-such-lsp",
    ]);
});

test("whitespace-only explicit path is configured and invalid", () => {
    const selection = resolveServer(input({
        explicitPath: "   ",
        isFile: existing("/home/dev/bin/freya-lsp"),
    }));
    assert.equal(selection.ok, false);
    assert.deepEqual(selection.invalidSetting, {
        setting: "freya.server.path",
        value: "   ",
    });
    assert.deepEqual(selection.searched, []);
});

test("stable channel honours a custom stable path", () => {
    const selection = resolveServer(input({
        stablePath: "/opt/freya/bin/freya-lsp",
        isFile: existing(
            "/opt/freya/bin/freya-lsp", "/opt/tools/bin/freya-lsp"),
    }));
    assertFound(
        selection, "/opt/freya/bin/freya-lsp", "channel-setting");
});

test("historical stablePath freya-lsp means a PATH search", () => {
    const selection = resolveServer(input({
        stablePath: "freya-lsp",
        isFile: existing("/home/dev/bin/freya-lsp"),
    }));
    assertFound(
        selection, "/home/dev/bin/freya-lsp", "channel-setting");
    assert.deepEqual(selection.searched, ["/opt/tools/bin/freya-lsp"]);
});


test("missing channel bare name fails instead of using the nightly install", () => {
    const selection = resolveServer(input({
        stablePath: "missing-lsp",
        isFile: existing("/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assert.equal(selection.ok, false);
    assert.deepEqual(selection.invalidSetting, {
        setting: "freya.server.stablePath",
        value: "missing-lsp",
    });
    assert.deepEqual(selection.searched, [
        "/opt/tools/bin/missing-lsp",
        "/home/dev/bin/missing-lsp",
    ]);
});

test("empty stable path searches PATH before the nightly install", () => {
    const selection = resolveServer(input({
        isFile: existing(
            "/home/dev/bin/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(selection, "/home/dev/bin/freya-lsp", "channel-path");
    assert.equal(selection.channel, "stable");
});

test("stable channel finds a nightly install when no stable exists", () => {
    const selection = resolveServer(input({
        isFile: existing("/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(
        selection,
        "/home/dev/.freya/nightly/bin/freya-lsp",
        "nightly-install");
    assert.equal(selection.channel, "stable");
});

test("nightly channel honours the nightly path setting", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        nightlyPath: "/opt/nightly/freya-lsp",
        isFile: existing(
            "/opt/nightly/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(
        selection, "/opt/nightly/freya-lsp", "channel-setting");
});


test("missing nightly path setting fails instead of using the install", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        nightlyPath: "/opt/nightly/freya-lsp",
        isFile: existing("/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assert.equal(selection.ok, false);
    assert.deepEqual(selection.invalidSetting, {
        setting: "freya.server.nightlyPath",
        value: "/opt/nightly/freya-lsp",
    });
    assert.deepEqual(
        selection.searched, ["/opt/nightly/freya-lsp"]);
});

test("FREYA_HOME nightly install wins over the home convention", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        freyaHome: "/srv/freya",
        isFile: existing(
            "/srv/freya/nightly/bin/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(
        selection, "/srv/freya/nightly/bin/freya-lsp",
        "nightly-install");
});

test("nightly install wins over freya-lsp-nightly on the PATH", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        isFile: existing(
            "/home/dev/.freya/nightly/bin/freya-lsp",
            "/opt/tools/bin/freya-lsp-nightly"),
    }));
    assertFound(
        selection,
        "/home/dev/.freya/nightly/bin/freya-lsp",
        "nightly-install");
});

test("nightly channel falls back to verified freya-lsp-nightly", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        isFile: existing("/home/dev/bin/freya-lsp-nightly"),
    }));
    assertFound(
        selection, "/home/dev/bin/freya-lsp-nightly", "channel-path");
    assert.deepEqual(selection.args, ["--stdio"]);
    assert.deepEqual(selection.searched, [
        "/home/dev/.freya/nightly/bin/freya-lsp",
        "/opt/tools/bin/freya-lsp-nightly",
    ]);
});

test("linux common locations are searched in order", () => {
    const usrBin = resolveServer(input({
        isFile: existing(
            "/usr/bin/freya-lsp",
            "/home/dev/.local/bin/freya-lsp",
            "/home/dev/.freya/bin/freya-lsp"),
    }));
    assertFound(usrBin, "/usr/bin/freya-lsp", "common-install");

    const localBin = resolveServer(input({
        isFile: existing(
            "/home/dev/.local/bin/freya-lsp",
            "/home/dev/.freya/bin/freya-lsp"),
    }));
    assertFound(
        localBin, "/home/dev/.local/bin/freya-lsp", "common-install");
    assert.deepEqual(localBin.searched.slice(-2), [
        "/usr/local/bin/freya-lsp",
        "/usr/bin/freya-lsp",
    ]);

    const freyaBin = resolveServer(input({
        isFile: existing("/home/dev/.freya/bin/freya-lsp"),
    }));
    assertFound(
        freyaBin, "/home/dev/.freya/bin/freya-lsp", "common-install");
    assert.deepEqual(freyaBin.searched.slice(-3), [
        "/usr/local/bin/freya-lsp",
        "/usr/bin/freya-lsp",
        "/home/dev/.local/bin/freya-lsp",
    ]);
});

test("macos common locations include homebrew, not ~/.local/bin", () => {
    const selection = resolveServer(input({
        platform: "darwin",
        homeDir: "/Users/dev",
        pathEnv: "/opt/tools/bin",
        isFile: existing("/opt/homebrew/bin/freya-lsp"),
    }));
    assertFound(
        selection, "/opt/homebrew/bin/freya-lsp", "common-install");
    assert.ok(selection.searched.includes("/usr/local/bin/freya-lsp"));
    assert.ok(!selection.searched.some(
        (candidate) => candidate.includes(".local")));

    const usrLocal = resolveServer(input({
        platform: "darwin",
        homeDir: "/Users/dev",
        pathEnv: "/opt/tools/bin",
        isFile: existing(
            "/usr/local/bin/freya-lsp",
            "/opt/homebrew/bin/freya-lsp"),
    }));
    assertFound(
        usrLocal, "/usr/local/bin/freya-lsp", "common-install");
});

test("windows common locations use the MSI install defaults", () => {
    const win = {
        platform: "win32",
        homeDir: "C:\\Users\\dev",
        pathEnv: "C:\\Tools;C:\\Windows",
        localAppData: "C:\\Users\\dev\\AppData\\Local",
        programFiles: "C:\\Program Files",
    };
    const perUser = resolveServer(input({
        ...win,
        isFile: existing(
            "C:\\Users\\dev\\AppData\\Local\\Programs\\Freya\\" +
                "freya-lsp.exe",
            "C:\\Program Files\\Freya\\freya-lsp.exe"),
    }));
    assertFound(
        perUser,
        "C:\\Users\\dev\\AppData\\Local\\Programs\\Freya\\" +
            "freya-lsp.exe",
        "common-install");

    const perMachine = resolveServer(input({
        ...win,
        isFile: existing("C:\\Program Files\\Freya\\freya-lsp.exe"),
    }));
    assertFound(
        perMachine,
        "C:\\Program Files\\Freya\\freya-lsp.exe",
        "common-install");
    assert.ok(perMachine.searched.includes(
        "C:\\Users\\dev\\AppData\\Local\\Programs\\Freya\\" +
        "freya-lsp.exe"));
});

test("windows sibling freya.exe is launched as freya lsp", () => {
    const selection = resolveServer(input({
        platform: "win32",
        homeDir: "C:\\Users\\dev",
        pathEnv: "C:\\Tools;C:\\Windows",
        localAppData: "C:\\Users\\dev\\AppData\\Local",
        programFiles: "C:\\Program Files",
        isFile: existing("C:\\Program Files\\Freya\\freya.exe"),
    }));
    assertFound(
        selection,
        "C:\\Program Files\\Freya\\freya.exe",
        "sibling-freya");
    assert.deepEqual(selection.args, ["lsp"]);
    assert.ok(selection.searched.includes(
        "C:\\Users\\dev\\.freya\\nightly\\bin\\freya-lsp.exe"));
    assert.ok(selection.searched.includes(
        "C:\\Program Files\\Freya\\freya-lsp.exe"));
});

test("windows bare names gain .exe and split PATH on semicolons", () => {
    const selection = resolveServer(input({
        platform: "win32",
        homeDir: "C:\\Users\\dev",
        explicitPath: "freya-lsp",
        pathEnv: "C:\\a;C:\\b",
        isFile: existing("C:\\b\\freya-lsp.exe"),
    }));
    assertFound(selection, "C:\\b\\freya-lsp.exe", "explicit");
    assert.deepEqual(selection.searched, ["C:\\a\\freya-lsp.exe"]);
});

test("windows nightly convention install uses the .exe name", () => {
    const selection = resolveServer(input({
        channel: "nightly",
        platform: "win32",
        homeDir: "C:\\Users\\dev",
        pathEnv: "C:\\Tools",
        isFile: existing(
            "C:\\Users\\dev\\.freya\\nightly\\bin\\freya-lsp.exe"),
    }));
    assertFound(
        selection,
        "C:\\Users\\dev\\.freya\\nightly\\bin\\freya-lsp.exe",
        "nightly-install");
});

test("sibling freya rescues an install without freya-lsp", () => {
    const selection = resolveServer(input({
        isFile: existing("/usr/local/bin/freya"),
    }));
    assertFound(selection, "/usr/local/bin/freya", "sibling-freya");
    // The manifest default --stdio must not reach freya:
    // freya takes the lsp subcommand and no --stdio.
    assert.deepEqual(selection.args, ["lsp"]);
});


test("missing explicit path does not fall back to a common freya-lsp", () => {
    const selection = resolveServer(input({
        explicitPath: "/opt/mine/freya-lsp",
        isFile: existing(
            "/opt/mine/freya", "/usr/local/bin/freya-lsp"),
    }));
    assert.equal(selection.ok, false);
    assert.equal(
        selection.invalidSetting.setting, "freya.server.path");
    assert.deepEqual(selection.searched, ["/opt/mine/freya-lsp"]);
});


test("sibling freya beside a missing explicit path is not used", () => {
    const selection = resolveServer(input({
        explicitPath: "/opt/mine/freya-lsp",
        isFile: existing("/opt/mine/freya"),
    }));
    assert.equal(selection.ok, false);
    assert.equal(
        selection.invalidSetting.setting, "freya.server.path");
});

test("freya on the PATH is the last resort, launched as freya lsp", () => {
    const selection = resolveServer(input({
        pathEnv: "/opt/tools/bin:/custom/bin",
        isFile: existing("/custom/bin/freya"),
    }));
    assertFound(selection, "/custom/bin/freya", "path-freya");
    assert.deepEqual(selection.args, ["lsp"]);
    assert.equal(
        selection.searched.at(-1), "/opt/tools/bin/freya");
});

test("explicit freya binary gets lsp unless args are configured", () => {
    const discovered = resolveServer(input({
        explicitPath: "freya",
        isFile: existing("/opt/tools/bin/freya"),
    }));
    assertFound(discovered, "/opt/tools/bin/freya", "explicit");
    assert.deepEqual(discovered.args, ["lsp"]);

    const configured = resolveServer(input({
        explicitPath: "freya",
        args: ["lsp"],
        argsExplicit: true,
        isFile: existing("/opt/tools/bin/freya"),
    }));
    assert.deepEqual(configured.args, ["lsp"]);
});

test("explicitly configured args are used exactly as written", () => {
    const fallbackFreya = resolveServer(input({
        args: ["lsp", "--verbose"],
        argsExplicit: true,
        isFile: existing("/home/dev/bin/freya"),
    }));
    assertFound(fallbackFreya, "/home/dev/bin/freya", "path-freya");
    assert.deepEqual(fallbackFreya.args, ["lsp", "--verbose"]);

    const lspBinary = resolveServer(input({
        args: ["--stdio", "--log"],
        argsExplicit: true,
        isFile: existing("/opt/tools/bin/freya-lsp"),
    }));
    assert.deepEqual(lspBinary.args, ["--stdio", "--log"]);
});

test("empty args synthesize from the command kind", () => {
    const lspBinary = resolveServer(input({
        args: [],
        argsExplicit: true,
        isFile: existing("/opt/tools/bin/freya-lsp"),
    }));
    assert.deepEqual(lspBinary.args, ["--stdio"]);

    const freya = resolveServer(input({
        args: [],
        argsExplicit: true,
        isFile: existing("/home/dev/bin/freya"),
    }));
    assert.deepEqual(freya.args, ["lsp"]);
});


test("total failure reports every searched location in order", () => {
    const selection = resolveServer(input({
        freyaHome: "/srv/freya",
    }));
    assert.equal(selection.ok, false);
    assert.equal(selection.channel, "stable");
    assert.equal(selection.invalidSetting, undefined);
    assert.deepEqual(selection.searched, [
        // 1. Stable default: freya-lsp on the PATH.
        "/opt/tools/bin/freya-lsp",
        "/home/dev/bin/freya-lsp",
        // 2. Nightly install convention.
        "/srv/freya/nightly/bin/freya-lsp",
        "/home/dev/.freya/nightly/bin/freya-lsp",
        // 3. Common install locations, then ~/.freya/bin.
        "/usr/local/bin/freya-lsp",
        "/usr/bin/freya-lsp",
        "/home/dev/.local/bin/freya-lsp",
        "/home/dev/.freya/bin/freya-lsp",
        // 4. Sibling freya beside each path-like candidate.
        "/srv/freya/nightly/bin/freya",
        "/home/dev/.freya/nightly/bin/freya",
        "/usr/local/bin/freya",
        "/usr/bin/freya",
        "/home/dev/.local/bin/freya",
        "/home/dev/.freya/bin/freya",
        // 5. freya on the PATH.
        "/opt/tools/bin/freya",
        "/home/dev/bin/freya",
    ]);
});

test("nightly total failure lists freya-lsp-nightly after the install", () => {
    const selection = resolveServer(input({ channel: "nightly" }));
    assert.equal(selection.ok, false);
    assert.equal(selection.channel, "nightly");
    assert.deepEqual(selection.searched.slice(0, 4), [
        "/home/dev/.freya/nightly/bin/freya-lsp",
        "/opt/tools/bin/freya-lsp-nightly",
        "/home/dev/bin/freya-lsp-nightly",
        "/usr/local/bin/freya-lsp",
    ]);
});


test("empty PATH still records the bare names that were wanted", () => {
    const selection = resolveServer(input({
        pathEnv: "",
    }));
    assert.equal(selection.ok, false);
    assert.equal(selection.invalidSetting, undefined);
    assert.equal(
        selection.searched[0],
        "freya-lsp on PATH (PATH is empty)");
    assert.equal(
        selection.searched.at(-1), "freya on PATH (PATH is empty)");

    const explicit = resolveServer(input({
        explicitPath: "my-lsp",
        pathEnv: "",
        isFile: existing("/usr/local/bin/freya-lsp"),
    }));
    assert.equal(explicit.ok, false);
    assert.deepEqual(explicit.invalidSetting, {
        setting: "freya.server.path",
        value: "my-lsp",
    });
    assert.deepEqual(explicit.searched, [
        "my-lsp on PATH (PATH is empty)",
    ]);
});


test("searched locations are deduplicated across steps", () => {
    const selection = resolveServer(input({
        pathEnv: "/usr/local/bin",
    }));
    assert.equal(selection.ok, false);
    const count = (candidate) => selection.searched.filter(
        (entry) => entry === candidate).length;
    assert.equal(count("/usr/local/bin/freya-lsp"), 1);
    assert.equal(count("/usr/local/bin/freya"), 1);
});

test("nightly extension defaults to the nightly channel", () => {
    const selection = resolveServer(input({
        channel: undefined,
        extensionVersion: "0.3.1",
        isFile: existing(
            "/opt/tools/bin/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    // Stable would have taken freya-lsp on the PATH first.
    assertFound(
        selection,
        "/home/dev/.freya/nightly/bin/freya-lsp",
        "nightly-install");
    assert.equal(selection.channel, "nightly");
});

test("stable extension defaults to the stable channel", () => {
    const selection = resolveServer(input({
        channel: undefined,
        extensionVersion: "0.2.0",
        isFile: existing(
            "/opt/tools/bin/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(selection, "/opt/tools/bin/freya-lsp", "channel-path");
    assert.equal(selection.channel, "stable");
});

test("explicit channel setting wins over the extension build", () => {
    const stableOnNightly = resolveServer(input({
        channel: "stable",
        extensionVersion: "0.3.1",
        isFile: existing(
            "/opt/tools/bin/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(
        stableOnNightly, "/opt/tools/bin/freya-lsp", "channel-path");
    assert.equal(stableOnNightly.channel, "stable");

    const nightlyOnStable = resolveServer(input({
        channel: "nightly",
        extensionVersion: "0.2.0",
        isFile: existing(
            "/opt/tools/bin/freya-lsp",
            "/home/dev/.freya/nightly/bin/freya-lsp"),
    }));
    assertFound(
        nightlyOnStable,
        "/home/dev/.freya/nightly/bin/freya-lsp",
        "nightly-install");
    assert.equal(nightlyOnStable.channel, "nightly");
});

test("default channel follows the odd-minor nightly scheme", () => {
    assert.equal(defaultChannelForVersion("0.3.1"), "nightly");
    assert.equal(defaultChannelForVersion("0.3.2"), "nightly");
    assert.equal(defaultChannelForVersion("0.99.3"), "nightly");
    assert.equal(defaultChannelForVersion("0.2.0"), "stable");
    assert.equal(defaultChannelForVersion("0.4.0"), "stable");
    assert.equal(defaultChannelForVersion("0.100.0"), "stable");
    assert.equal(defaultChannelForVersion(""), "stable");
    assert.equal(defaultChannelForVersion("nightly"), "stable");
    assert.equal(effectiveChannel(undefined, "0.3.1"), "nightly");
    assert.equal(effectiveChannel("stable", "0.3.1"), "stable");
    assert.equal(effectiveChannel("nightly", "0.2.0"), "nightly");
});

test("unknown channel values parse as stable", () => {
    assert.equal(parseChannel("nightly"), "nightly");
    assert.equal(parseChannel("stable"), "stable");
    assert.equal(parseChannel("beta"), "stable");
    assert.equal(parseChannel(""), "stable");
});
