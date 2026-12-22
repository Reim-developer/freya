import assert from "node:assert/strict";
import test from "node:test";
import {
    channelVersion,
    nextStableVersion,
    parseVersion,
    readBaseVersion,
    validateDate,
} from "../scripts/channel-version.mjs";

test("stable channel stamps the committed version", () => {
    assert.equal(channelVersion("0.2.0", "stable"), "0.2.0");
    assert.equal(channelVersion("0.2.1", "stable"), "0.2.1");
});

test("nightly channel uses the odd minor and the date", () => {
    assert.equal(
        channelVersion("0.2.0", "nightly", "20261223"),
        "0.3.20261223");
    assert.equal(
        channelVersion("0.2.1", "nightly", "20261224"),
        "0.3.20261224");
});

test("nightly versions sort between stable releases", () => {
    const stable = parseVersion(channelVersion("0.2.0", "stable"));
    const nightly = parseVersion(
        channelVersion("0.2.0", "nightly", "20261223"));
    const next = parseVersion(nextStableVersion("0.2.0"));
    assert.ok(nightly.minor > stable.minor);
    assert.ok(next.minor > nightly.minor);
    assert.equal(nextStableVersion("0.2.0"), "0.4.0");
});

test("the minor never rolls over into 1.0.0", () => {
    assert.equal(
        channelVersion("0.98.0", "nightly", "20261223"),
        "0.99.20261223");
    assert.equal(nextStableVersion("0.98.0"), "0.100.0");
});

test("an odd minor cannot be a stable base", () => {
    assert.throws(
        () => channelVersion("0.3.0", "stable"), /odd minor/);
    assert.throws(
        () => channelVersion("0.3.0", "nightly", "20261223"),
        /odd minor/);
});

test("prerelease suffixes are rejected as a base version", () => {
    assert.throws(
        () => parseVersion("0.2.0-nightly.20261223"), /invalid/);
    assert.throws(() => parseVersion("0.2"), /invalid/);
    assert.throws(() => parseVersion("v0.2.0"), /invalid/);
});

test("nightly dates must be real calendar dates", () => {
    assert.equal(validateDate("20240229"), "20240229");
    assert.throws(() => validateDate("20230229"), /not a real date/);
    assert.throws(() => validateDate("20261301"), /not a real date/);
    assert.throws(() => validateDate("2026-12-23"), /YYYYMMDD/);
    assert.throws(
        () => channelVersion("0.2.0", "nightly", "20260230"),
        /not a real date/);
});

test("unknown channels are rejected", () => {
    assert.throws(
        () => channelVersion("0.2.0", "beta"), /unknown channel/);
});

test("the committed base version is a stable version", () => {
    const base = readBaseVersion();
    assert.equal(parseVersion(base).minor % 2, 0);
});
