import * as path from "node:path";

/**
 * FreyaLSP server discovery.
 *
 * The extension ships on two channels (stable and nightly
 * prerelease), and the language server binary it launches is
 * selected independently through the same channel names. A
 * candidate is only ever launched after it has been verified
 * to exist as a file: a bare name is searched on the `PATH`
 * and a path-like value is checked as written. A configured
 * value that does not resolve fails the launch naming the
 * setting: an explicit path is the user's instruction, and
 * silently launching a different binary would mask the
 * misconfiguration. Only unset values discover. The chain,
 * in order:
 *
 * 1. The explicit `freya.server.path`.
 * 2. The channel path (`freya.server.stablePath` on the
 *    stable channel, `freya.server.nightlyPath` on the
 *    nightly channel). When the stable path is empty, the
 *    `PATH` is searched for `freya-lsp`, the historical
 *    stable default.
 * 3. The nightly install convention,
 *    `$FREYA_HOME/nightly/bin/freya-lsp`, then
 *    `~/.freya/nightly/bin/freya-lsp`. On the nightly
 *    channel with no nightly path configured, the `PATH`
 *    is then searched for `freya-lsp-nightly`, the
 *    historical nightly fallback.
 * 4. Common install locations for the platform (the MSI
 *    defaults on Windows, `/usr/local/bin` and friends on
 *    macOS and Linux), then `~/.freya/bin/freya-lsp`.
 * 5. A sibling `freya` binary beside any path-like
 *    `freya-lsp` candidate searched above, launched as
 *    `freya lsp`. This rescues installs that ship `freya`
 *    without a separate `freya-lsp`; `freya lsp` runs the
 *    same server in-process.
 * 6. A `freya` binary found on the `PATH`, launched as
 *    `freya lsp`.
 *
 * When nothing exists, resolution fails with the ordered
 * list of every location searched, so the caller can name
 * them instead of surfacing a raw spawn error. A failure
 * from a configured value names that setting and value in
 * `invalidSetting`, and its searched list holds only the
 * locations that value was checked at: nothing behind it
 * was searched, let alone launched.
 *
 * Arguments follow the resolved command kind. `freya-lsp`
 * takes `--stdio`; `freya` takes the `lsp` subcommand and
 * no `--stdio`. When the user has explicitly configured
 * `freya.server.args`, those arguments are used exactly as
 * written for whichever command resolves; otherwise they
 * are synthesized from the command kind, so a discovered
 * `freya` fallback is never handed `--stdio`.
 *
 * The channel itself defaults from the extension build: a
 * nightly (odd-minor) extension defaults to the nightly
 * channel and a stable (even-minor) extension to the
 * stable channel. An explicitly configured `freya.channel`
 * always wins over that default.
 *
 * This module imports nothing from `vscode` so the
 * resolution rules are unit-testable outside the extension
 * host. Every environment input (platform, home directory,
 * `PATH`, install roots, file existence) arrives through
 * `ServerSelectionInput`.
 */

export type FreyaChannel = "stable" | "nightly";

export type ServerSource =
    | "explicit"
    | "channel-setting"
    | "channel-path"
    | "nightly-install"
    | "common-install"
    | "sibling-freya"
    | "path-freya";

export interface ServerSelectionInput {
    /**
     * The explicitly configured `freya.channel`, or
     * `undefined` when the user has not set it. Unset means
     * "default from the extension build"; see
     * `extensionVersion`.
     */
    readonly channel: FreyaChannel | undefined;
    /**
     * The running extension's version, for example `0.2.0`
     * (stable) or `0.3.1` (nightly). Only consulted when
     * `channel` is `undefined`.
     */
    readonly extensionVersion: string;
    /**
     * `freya.server.path`; empty means "use the channel".
     * A non-empty value that does not resolve fails
     * resolution instead of falling through to discovery.
     */
    readonly explicitPath: string;
    /**
     * `freya.server.stablePath`; empty means "search the
     * `PATH` for `freya-lsp`, then keep discovering". The
     * historical value `freya-lsp` means the same `PATH`
     * search, checked at the channel step. A non-empty
     * value that does not resolve fails resolution.
     */
    readonly stablePath: string;
    /**
     * `freya.server.nightlyPath`; empty means "nightly
     * install convention, then `freya-lsp-nightly` on the
     * `PATH`, then keep discovering". A non-empty value
     * that does not resolve fails resolution.
     */
    readonly nightlyPath: string;
    /** `freya.server.args` as configured, default included. */
    readonly args: readonly string[];
    /**
     * Whether the user explicitly set `freya.server.args`
     * (as opposed to receiving the manifest default).
     * Explicit arguments are used verbatim; unset arguments
     * are synthesized from the resolved command kind.
     */
    readonly argsExplicit: boolean;
    readonly platform: NodeJS.Platform;
    readonly homeDir: string;
    readonly freyaHome: string | undefined;
    /** The `PATH` environment value, split per platform. */
    readonly pathEnv: string | undefined;
    /** Windows `%LOCALAPPDATA%`; ignored off Windows. */
    readonly localAppData: string | undefined;
    /** Windows `%ProgramFiles%`; ignored off Windows. */
    readonly programFiles: string | undefined;
    /** Whether a candidate exists as a spawnable file. */
    readonly isFile: (candidate: string) => boolean;
}

export interface ServerSelection {
    readonly ok: true;
    readonly channel: FreyaChannel;
    /** A verified existing file; never a bare name. */
    readonly command: string;
    readonly args: readonly string[];
    readonly source: ServerSource;
    /** Locations checked and missed before `command`. */
    readonly searched: readonly string[];
}

export interface ServerResolutionFailure {
    readonly ok: false;
    readonly channel: FreyaChannel;
    /** Every location checked, in chain order. */
    readonly searched: readonly string[];
    /**
     * The configured setting whose non-empty value did
     * not resolve, when that is why resolution failed:
     * no later step was searched. `undefined` when
     * discovery ran to the end and found nothing.
     */
    readonly invalidSetting:
        | { readonly setting: string; readonly value: string }
        | undefined;
}

export type ServerResolution =
    | ServerSelection
    | ServerResolutionFailure;

export function parseChannel(value: string): FreyaChannel {
    return value === "nightly" ? "nightly" : "stable";
}

/**
 * The channel an extension build defaults to when the user
 * has not configured one: odd minor is a nightly
 * prerelease, even minor is stable. An unparseable version
 * defaults to stable rather than guessing nightly.
 */
export function defaultChannelForVersion(
    version: string,
): FreyaChannel {
    const match = /^\d+\.(\d+)\.\d+$/.exec(version.trim());
    if (match === null || match[1] === undefined) {
        return "stable";
    }
    return Number(match[1]) % 2 === 1 ? "nightly" : "stable";
}

/** The effective channel: explicit setting, else build. */
export function effectiveChannel(
    configured: FreyaChannel | undefined,
    extensionVersion: string,
): FreyaChannel {
    return configured ?? defaultChannelForVersion(extensionVersion);
}

interface PlatformPaths {
    readonly join: (...parts: string[]) => string;
    readonly dirname: (candidate: string) => string;
    readonly basename: (candidate: string) => string;
    readonly delimiter: string;
    readonly exe: string;
    readonly lspName: string;
    readonly nightlyName: string;
    readonly freyaName: string;
}

function platformPaths(platform: NodeJS.Platform): PlatformPaths {
    const win32 = platform === "win32";
    const implement = win32 ? path.win32 : path.posix;
    const exe = win32 ? ".exe" : "";
    return {
        join: (...parts) => implement.join(...parts),
        dirname: (candidate) => implement.dirname(candidate),
        basename: (candidate) => implement.basename(candidate),
        delimiter: win32 ? ";" : ":",
        exe,
        lspName: `freya-lsp${exe}`,
        nightlyName: `freya-lsp-nightly${exe}`,
        freyaName: `freya${exe}`,
    };
}

/**
 * Whether a configured value names a location rather than
 * a bare command to search for on the `PATH`. A value with
 * a directory separator (or a Windows drive prefix) is
 * verified as written; anything else is a bare name.
 */
function isPathLike(value: string, platform: NodeJS.Platform): boolean {
    if (value.includes("/")) {
        return true;
    }
    return platform === "win32" &&
        (value.includes("\\") || /^[A-Za-z]:/.test(value));
}

/**
 * The file name to search for a bare command. On Windows a
 * bare name without an extension gains `.exe`, which covers
 * `freya` and `freya-lsp` without implementing `PATHEXT`.
 */
function bareFileName(value: string, paths: PlatformPaths): string {
    if (paths.exe !== "" && !value.includes(".")) {
        return `${value}${paths.exe}`;
    }
    return value;
}

function isFreyaCommand(
    command: string,
    paths: PlatformPaths,
): boolean {
    const base = paths.basename(command);
    const stem = paths.exe !== "" &&
            base.toLowerCase().endsWith(paths.exe)
        ? base.slice(0, -paths.exe.length)
        : base;
    return stem === "freya";
}

function resolveArgs(
    input: ServerSelectionInput,
    command: string,
    paths: PlatformPaths,
): readonly string[] {
    if (input.argsExplicit && input.args.length > 0) {
        return input.args;
    }
    return isFreyaCommand(command, paths) ? ["lsp"] : ["--stdio"];
}

export function resolveServer(
    input: ServerSelectionInput,
): ServerResolution {
    const paths = platformPaths(input.platform);
    const channel = effectiveChannel(
        input.channel, input.extensionVersion);
    const searched: string[] = [];
    const seen = new Set<string>();
    // Directories holding a path-like freya-lsp candidate,
    // in first-searched order, for the sibling-freya step.
    // PATH directories are excluded: a freya beside a bare
    // name searched there is the PATH freya of the last
    // step.
    const siblingDirs: string[] = [];

    const check = (candidate: string): boolean => {
        if (seen.has(candidate)) {
            return false;
        }
        seen.add(candidate);
        if (input.isFile(candidate)) {
            return true;
        }
        searched.push(candidate);
        return false;
    };

    const found = (
        command: string,
        source: ServerSource,
    ): ServerSelection => ({
        ok: true,
        channel,
        command,
        args: resolveArgs(input, command, paths),
        source,
        searched,
    });

    const pathDirs = (input.pathEnv ?? "")
        .split(paths.delimiter)
        .map((dir) => dir.trim())
        .filter((dir) => dir !== "");

    // Verify one configured value: path-like as written,
    // bare by searching the PATH. Returns the verified
    // command, or undefined after recording every miss.
    const checkConfigured = (value: string): string | undefined => {
        if (isPathLike(value, input.platform)) {
            const dir = paths.dirname(value);
            if (!siblingDirs.includes(dir)) {
                siblingDirs.push(dir);
            }
            return check(value) ? value : undefined;
        }
        const name = bareFileName(value, paths);
        if (pathDirs.length === 0) {
            // Nothing to search, but the configured name
            // still belongs in the searched list.
            const entry = `${name} on PATH (PATH is empty)`;
            if (!seen.has(entry)) {
                seen.add(entry);
                searched.push(entry);
            }
            return undefined;
        }
        for (const dir of pathDirs) {
            const candidate = paths.join(dir, name);
            if (check(candidate)) {
                return candidate;
            }
        }
        return undefined;
    };

    const invalid = (
        setting: string,
        value: string,
    ): ServerResolutionFailure => ({
        ok: false,
        channel,
        searched,
        invalidSetting: { setting, value },
    });

    // 1. Explicit server path. A configured value that
    // does not resolve is an error, never a fallthrough:
    // launching whatever discovery finds behind it would
    // run a different server than the one named. A
    // whitespace-only value is configured and invalid;
    // only the empty value means "use the channel".
    const explicit = input.explicitPath.trim();
    if (explicit !== "") {
        const command = checkConfigured(explicit);
        if (command !== undefined) {
            return found(command, "explicit");
        }
        return invalid("freya.server.path", explicit);
    }
    if (input.explicitPath !== "") {
        return invalid(
            "freya.server.path", input.explicitPath);
    }

    // 2. Channel path. An empty stable path keeps the
    // historical default of freya-lsp on the PATH; an
    // empty nightly path defers its historical default,
    // freya-lsp-nightly on the PATH, until after the
    // nightly install convention below.
    const channelSetting = channel === "stable"
        ? "freya.server.stablePath"
        : "freya.server.nightlyPath";
    const channelValue = channel === "stable"
        ? input.stablePath
        : input.nightlyPath;
    const channelPath = channelValue.trim();
    if (channelPath !== "") {
        const command = checkConfigured(channelPath);
        if (command !== undefined) {
            return found(command, "channel-setting");
        }
        return invalid(channelSetting, channelPath);
    }
    if (channelValue !== "") {
        return invalid(channelSetting, channelValue);
    }
    if (channel === "stable") {
        const command = checkConfigured("freya-lsp");
        if (command !== undefined) {
            return found(command, "channel-path");
        }
    }

    // 3. Nightly install convention, on both channels: a
    // stable extension with no stable server still finds a
    // nightly install rather than failing.
    const home = input.homeDir.trim();
    const nightlyRoots: string[] = [];
    if (input.freyaHome !== undefined &&
        input.freyaHome.trim() !== "") {
        nightlyRoots.push(input.freyaHome.trim());
    }
    if (home !== "") {
        nightlyRoots.push(paths.join(home, ".freya"));
    }
    for (const root of nightlyRoots) {
        const candidate = paths.join(
            root, "nightly", "bin", paths.lspName);
        const dir = paths.dirname(candidate);
        if (!siblingDirs.includes(dir)) {
            siblingDirs.push(dir);
        }
        if (check(candidate)) {
            return found(candidate, "nightly-install");
        }
    }
    if (channel === "nightly" && channelPath === "") {
        const command = checkConfigured("freya-lsp-nightly");
        if (command !== undefined) {
            return found(command, "channel-path");
        }
    }

    // 4. Common install locations, then ~/.freya/bin.
    const common: string[] = [];
    if (input.platform === "win32") {
        const localAppData = input.localAppData?.trim() ?? "";
        if (localAppData !== "") {
            common.push(paths.join(
                localAppData, "Programs", "Freya", paths.lspName));
        }
        const programFiles = input.programFiles?.trim() ?? "";
        if (programFiles !== "") {
            common.push(paths.join(
                programFiles, "Freya", paths.lspName));
        }
    } else if (input.platform === "darwin") {
        common.push(paths.join("/usr/local/bin", paths.lspName));
        common.push(paths.join("/opt/homebrew/bin", paths.lspName));
    } else {
        common.push(paths.join("/usr/local/bin", paths.lspName));
        common.push(paths.join("/usr/bin", paths.lspName));
        if (home !== "") {
            common.push(paths.join(
                home, ".local", "bin", paths.lspName));
        }
    }
    if (home !== "") {
        common.push(paths.join(
            home, ".freya", "bin", paths.lspName));
    }
    for (const candidate of common) {
        const dir = paths.dirname(candidate);
        if (!siblingDirs.includes(dir)) {
            siblingDirs.push(dir);
        }
        if (check(candidate)) {
            return found(candidate, "common-install");
        }
    }

    // 5. A sibling freya beside any searched freya-lsp
    // candidate, launched as `freya lsp`.
    for (const dir of siblingDirs) {
        const candidate = paths.join(dir, paths.freyaName);
        if (check(candidate)) {
            return found(candidate, "sibling-freya");
        }
    }

    // 6. A freya on the PATH, launched as `freya lsp`.
    const pathFreya = checkConfigured("freya");
    if (pathFreya !== undefined) {
        return found(pathFreya, "path-freya");
    }

    return {
        ok: false,
        channel,
        searched,
        invalidSetting: undefined,
    };
}
