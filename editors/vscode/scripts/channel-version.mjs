#!/usr/bin/env node
/**
 * VS Code extension channel versioning.
 *
 * The Marketplace does not accept semver prerelease suffixes
 * such as `0.2.0-nightly.20261223`, so the two channels are
 * encoded in the minor number, the scheme VS Code documents
 * for pre-release extensions:
 *
 * - Stable releases use an even minor: 0.2.0, 0.2.1, 0.4.0.
 *   The version committed in package.json is always the next
 *   stable version.
 * - Nightly prereleases use the following odd minor with the
 *   build date as the patch number: 0.3.20261223. Dates make
 *   every nightly strictly newer than the previous one and
 *   older than the next stable release.
 * - The minor number never rolls over into the major number:
 *   after 0.98.x stable and 0.99.<date> nightly comes 0.100.0,
 *   not 1.0.0. A 1.0.0 release is a stability decision, made
 *   explicitly, never by arithmetic.
 */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const VERSION_PATTERN = /^(\d+)\.(\d+)\.(\d+)$/;
const DATE_PATTERN = /^(\d{4})(\d{2})(\d{2})$/;

export function parseVersion(version) {
    const match = VERSION_PATTERN.exec(version);
    if (match === null) {
        throw new Error(
            `invalid extension version "${version}": expected ` +
            "MAJOR.MINOR.PATCH with no prerelease suffix");
    }
    return {
        major: Number(match[1]),
        minor: Number(match[2]),
        patch: Number(match[3]),
    };
}

export function formatVersion({ major, minor, patch }) {
    return `${major}.${minor}.${patch}`;
}

function requireStableBase(base) {
    const parsed = parseVersion(base);
    if (parsed.minor % 2 !== 0) {
        throw new Error(
            `stable base version ${base} has an odd minor; ` +
            "odd minors are reserved for nightly prereleases");
    }
    return parsed;
}

export function validateDate(date) {
    const match = DATE_PATTERN.exec(date);
    if (match === null) {
        throw new Error(
            `invalid nightly date "${date}": expected YYYYMMDD`);
    }
    const year = Number(match[1]);
    const month = Number(match[2]);
    const day = Number(match[3]);
    const roundTrip = new Date(Date.UTC(year, month - 1, day));
    if (roundTrip.getUTCFullYear() !== year ||
        roundTrip.getUTCMonth() !== month - 1 ||
        roundTrip.getUTCDate() !== day) {
        throw new Error(`invalid nightly date "${date}": not a real date`);
    }
    return date;
}

export function todayUtc(now = new Date()) {
    const year = now.getUTCFullYear();
    const month = String(now.getUTCMonth() + 1).padStart(2, "0");
    const day = String(now.getUTCDate()).padStart(2, "0");
    return `${year}${month}${day}`;
}

/**
 * The version to stamp on a package for `channel`, derived
 * from the stable base version committed in package.json.
 */
export function channelVersion(base, channel, date = todayUtc()) {
    const parsed = requireStableBase(base);
    if (channel === "stable") {
        return formatVersion(parsed);
    }
    if (channel === "nightly") {
        return formatVersion({
            major: parsed.major,
            minor: parsed.minor + 1,
            patch: Number(validateDate(date)),
        });
    }
    throw new Error(
        `unknown channel "${channel}": expected stable or nightly`);
}

/**
 * The stable version after `base`. Skips the odd nightly
 * minor and never rolls over to the next major number.
 */
export function nextStableVersion(base) {
    const parsed = requireStableBase(base);
    return formatVersion({
        major: parsed.major,
        minor: parsed.minor + 2,
        patch: 0,
    });
}

export function readBaseVersion(
    packageJsonPath = join(
        dirname(fileURLToPath(import.meta.url)), "..", "package.json"),
) {
    const manifest = JSON.parse(readFileSync(packageJsonPath, "utf8"));
    requireStableBase(manifest.version);
    return manifest.version;
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
    const [channel, date] = process.argv.slice(2);
    if (channel !== "stable" && channel !== "nightly") {
        console.error(
            "usage: channel-version.mjs <stable|nightly> [YYYYMMDD]");
        process.exit(2);
    }
    console.log(channelVersion(readBaseVersion(), channel, date));
}
