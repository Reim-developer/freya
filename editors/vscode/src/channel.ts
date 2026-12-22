import * as path from "node:path";

/**
 * FreyaLSP release-channel resolution.
 *
 * The extension itself ships on two channels (stable and
 * nightly prerelease), and the language server binary it
 * launches is selected independently through the same channel
 * names:
 *
 * - An explicit `freya.server.path` always wins. It is the
 *   escape hatch for a locally built server, and selecting a
 *   channel never overrides it silently.
 * - The stable channel launches `freya.server.stablePath`,
 *   defaulting to `freya-lsp` on the `PATH`.
 * - The nightly channel launches `freya.server.nightlyPath`
 *   when set, otherwise the first existing binary under the
 *   nightly install convention (`$FREYA_HOME/nightly/bin/`,
 *   then `~/.freya/nightly/bin/`), otherwise
 *   `freya-lsp-nightly` on the `PATH`.
 *
 * This module imports nothing from `vscode` so the resolution
 * rules are unit-testable outside the extension host.
 */

export type FreyaChannel = "stable" | "nightly";

export type ServerSource =
    | "explicit"
    | "stable"
    | "nightly-setting"
    | "nightly-install"
    | "nightly-path";

export interface ServerSelectionInput {
    readonly channel: FreyaChannel;
    /** `freya.server.path`; empty means "use the channel". */
    readonly explicitPath: string;
    /** `freya.server.stablePath`; empty means `freya-lsp`. */
    readonly stablePath: string;
    /** `freya.server.nightlyPath`; empty means convention. */
    readonly nightlyPath: string;
    readonly args: readonly string[];
    readonly platform: NodeJS.Platform;
    readonly homeDir: string;
    readonly freyaHome: string | undefined;
    readonly exists: (candidate: string) => boolean;
}

export interface ServerSelection {
    readonly channel: FreyaChannel;
    readonly command: string;
    readonly args: readonly string[];
    readonly source: ServerSource;
}

export function parseChannel(value: string): FreyaChannel {
    return value === "nightly" ? "nightly" : "stable";
}

function nightlyCandidates(input: ServerSelectionInput): string[] {
    const join = input.platform === "win32"
        ? path.win32.join
        : path.posix.join;
    const binary = input.platform === "win32"
        ? "freya-lsp.exe"
        : "freya-lsp";
    const roots: string[] = [];
    if (input.freyaHome !== undefined && input.freyaHome.trim() !== "") {
        roots.push(input.freyaHome.trim());
    }
    if (input.homeDir.trim() !== "") {
        roots.push(join(input.homeDir.trim(), ".freya"));
    }
    return roots.map((root) => join(root, "nightly", "bin", binary));
}

export function resolveServer(
    input: ServerSelectionInput,
): ServerSelection {
    const args = input.args.length > 0 ? input.args : ["--stdio"];
    const explicit = input.explicitPath.trim();
    if (explicit !== "") {
        return {
            channel: input.channel,
            command: explicit,
            args,
            source: "explicit",
        };
    }
    if (input.channel === "stable") {
        const stable = input.stablePath.trim();
        return {
            channel: input.channel,
            command: stable !== "" ? stable : "freya-lsp",
            args,
            source: "stable",
        };
    }
    const nightly = input.nightlyPath.trim();
    if (nightly !== "") {
        return {
            channel: input.channel,
            command: nightly,
            args,
            source: "nightly-setting",
        };
    }
    for (const candidate of nightlyCandidates(input)) {
        if (input.exists(candidate)) {
            return {
                channel: input.channel,
                command: candidate,
                args,
                source: "nightly-install",
            };
        }
    }
    return {
        channel: input.channel,
        command: "freya-lsp-nightly",
        args,
        source: "nightly-path",
    };
}
