import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import * as vscode from "vscode";
import {
    LanguageClient,
    LanguageClientOptions,
    ServerOptions,
    TransportKind,
} from "vscode-languageclient/node";
import {
    effectiveChannel,
    FreyaChannel,
    parseChannel,
    resolveServer,
    ServerResolution,
} from "./channel";

let client: LanguageClient | undefined;
let restarting = false;
let extensionVersion = "";
let output: vscode.OutputChannel | undefined;

interface FreyaOptions {
    readonly backgroundIndex: boolean;
    readonly inlayHints: {
        readonly parameterNames: boolean;
        readonly typeHints: boolean;
    };
}

function readOptions(): FreyaOptions {
    const config = vscode.workspace.getConfiguration("freya");
    return {
        backgroundIndex: config.get<boolean>("backgroundIndex", true),
        inlayHints: {
            parameterNames: config.get<boolean>(
                "inlayHints.parameterNames", true),
            typeHints: config.get<boolean>(
                "inlayHints.typeHints", true),
        },
    };
}

/**
 * The value the user explicitly set for a setting, at any
 * scope, or `undefined` when only the manifest default
 * applies. This is what distinguishes "unset" from an
 * explicit value equal to the default.
 */
function configuredValue<T>(
    config: vscode.WorkspaceConfiguration,
    key: string,
): T | undefined {
    const inspected = config.inspect<T>(key);
    if (inspected === undefined) {
        return undefined;
    }
    return inspected.workspaceFolderValue ??
        inspected.workspaceValue ??
        inspected.globalValue;
}

function configuredChannel(
    config: vscode.WorkspaceConfiguration,
): FreyaChannel | undefined {
    const value = configuredValue<string>(config, "channel");
    return value === undefined ? undefined : parseChannel(value);
}

/**
 * Whether a candidate is an existing file the extension
 * host could actually spawn: a regular file, executable
 * where the platform has an executable bit. A directory or
 * a non-executable file named like the server falls
 * through discovery instead of failing at spawn time.
 */
function isExecutableFile(candidate: string): boolean {
    try {
        if (!fs.statSync(candidate).isFile()) {
            return false;
        }
        if (process.platform !== "win32") {
            fs.accessSync(candidate, fs.constants.X_OK);
        }
        return true;
    } catch {
        return false;
    }
}

function selectServer(): ServerResolution {
    const config = vscode.workspace.getConfiguration("freya");
    return resolveServer({
        channel: configuredChannel(config),
        extensionVersion,
        explicitPath: config.get<string>("server.path", ""),
        stablePath: config.get<string>("server.stablePath", ""),
        nightlyPath: config.get<string>("server.nightlyPath", ""),
        args: config.get<string[]>("server.args", ["--stdio"]),
        argsExplicit:
            configuredValue<string[]>(config, "server.args") !==
            undefined,
        platform: process.platform,
        homeDir: os.homedir(),
        freyaHome: process.env["FREYA_HOME"],
        pathEnv: process.env["PATH"] ?? process.env["Path"],
        localAppData: process.env["LOCALAPPDATA"],
        programFiles: process.env["ProgramFiles"] ??
            process.env["PROGRAMFILES"],
        isFile: isExecutableFile,
    });
}

function nightlyInstallHint(): string {
    const binary = process.platform === "win32"
        ? "freya-lsp.exe"
        : "freya-lsp";
    return path.join(
        os.homedir(), ".freya", "nightly", "bin", binary);
}

function reportResolutionFailure(
    resolution: Extract<ServerResolution, { ok: false }>,
): void {
    const searched = resolution.searched.length > 0
        ? resolution.searched.join(", ")
        : "(no locations to search)";
    if (resolution.invalidSetting !== undefined) {
        const { setting, value } = resolution.invalidSetting;
        output?.appendLine(
            `FreyaLSP (${resolution.channel}): ${setting} ` +
            `is set to "${value}", but no executable ` +
            `server binary exists there. Searched: ` +
            `${searched}. No other binary was used.`);
        void vscode.window.showErrorMessage(
            `FreyaLSP (${resolution.channel}) did not ` +
            `start: ${setting} is set to "${value}", but ` +
            "no executable server binary exists there " +
            `(searched: ${searched}), and no other binary ` +
            `was used instead. Fix ${setting}, or clear ` +
            "it to use server discovery, then run " +
            "\"Freya: Restart Language Server\".");
        return;
    }
    output?.appendLine(
        `FreyaLSP (${resolution.channel}): no language ` +
        `server binary found. Searched: ${searched}`);
    void vscode.window.showErrorMessage(
        `FreyaLSP (${resolution.channel}) could not find a ` +
        "language server binary, so no server was started. " +
        `Searched: ${searched}. Install a Freya nightly ` +
        "(extract the nightly archive so its bin/freya-lsp " +
        `lands at ${nightlyInstallHint()}) or a Freya ` +
        "release that contains freya-lsp, set " +
        "freya.server.path to the server binary, or add " +
        "its bin directory to PATH, then run " +
        "\"Freya: Restart Language Server\".");
}

/**
 * Resolve and start the server. On resolution failure no
 * client is constructed and `undefined` is returned; the
 * searched locations and the concrete fixes are shown
 * instead of a raw spawn error.
 */
function startClient(): LanguageClient | undefined {
    const resolution = selectServer();
    if (!resolution.ok) {
        reportResolutionFailure(resolution);
        return undefined;
    }
    output?.appendLine(
        `FreyaLSP (${resolution.channel}): launching ` +
        `${resolution.command} ${resolution.args.join(" ")} ` +
        `(${resolution.source})`);
    const serverOptions: ServerOptions = {
        command: resolution.command,
        args: [...resolution.args],
        transport: TransportKind.stdio,
    };
    const clientOptions: LanguageClientOptions = {
        documentSelector: [
            { scheme: "file", language: "freya" },
            { scheme: "untitled", language: "freya" },
        ],
        initializationOptions: readOptions(),
        synchronize: {
            configurationSection: "freya",
            fileEvents: vscode.workspace.createFileSystemWatcher(
                "**/*.frey"),
        },
    };
    const next = new LanguageClient(
        "freya", "FreyaLSP", serverOptions, clientOptions);
    next.start().catch((error: unknown) => {
        const detail = error instanceof Error
            ? error.message
            : String(error);
        output?.appendLine(
            `FreyaLSP (${resolution.channel}): ` +
            `${resolution.command} failed to start: ${detail}`);
        void vscode.window.showErrorMessage(
            `FreyaLSP (${resolution.channel}) failed to start ` +
            `"${resolution.command}": ${detail}. Check ` +
            "freya.server.args and the freya.server.* " +
            "settings, or set freya.server.path to a working " +
            "server binary.");
    });
    return next;
}

async function restartClient(): Promise<void> {
    if (restarting) {
        return;
    }
    restarting = true;
    try {
        if (client !== undefined) {
            const previous = client;
            client = undefined;
            await previous.stop();
        }
        client = startClient();
    } finally {
        restarting = false;
    }
}

async function selectChannel(): Promise<void> {
    const config = vscode.workspace.getConfiguration("freya");
    const current = effectiveChannel(
        configuredChannel(config), extensionVersion);
    const picked = await vscode.window.showQuickPick(
        [
            {
                label: "stable",
                description:
                    "Prefer a released FreyaLSP " +
                    "(freya.server.stablePath, or freya-lsp " +
                    "on PATH); falls back to a nightly " +
                    "install, common install locations, and " +
                    "freya lsp",
                channel: "stable" as FreyaChannel,
            },
            {
                label: "nightly",
                description:
                    "Prefer a nightly FreyaLSP " +
                    "(freya.server.nightlyPath, " +
                    "~/.freya/nightly/bin, or " +
                    "freya-lsp-nightly on PATH); falls back " +
                    "to common install locations and freya lsp",
                channel: "nightly" as FreyaChannel,
            },
        ],
        {
            placeHolder: `FreyaLSP channel (current: ${current})`,
            canPickMany: false,
        });
    if (picked === undefined) {
        return;
    }
    const target = vscode.workspace.workspaceFolders !== undefined &&
            vscode.workspace.workspaceFolders.length > 0
        ? vscode.ConfigurationTarget.Workspace
        : vscode.ConfigurationTarget.Global;
    await config.update("channel", picked.channel, target);
    const explicit = config.get<string>("server.path", "").trim();
    if (explicit !== "") {
        void vscode.window.showWarningMessage(
            `freya.server.path is set to "${explicit}" and ` +
            `takes precedence over the ${picked.channel} ` +
            "channel; if it does not exist, no server " +
            "starts. Clear it to use channel discovery.");
    }
    await restartClient();
}

export function activate(context: vscode.ExtensionContext): void {
    const version: unknown = context.extension.packageJSON.version;
    extensionVersion = typeof version === "string" ? version : "";
    output = vscode.window.createOutputChannel("Freya");
    client = startClient();
    context.subscriptions.push(
        output,
        vscode.commands.registerCommand("freya.restartServer",
            async () => {
                await restartClient();
            }),
        vscode.commands.registerCommand("freya.selectChannel",
            async () => {
                await selectChannel();
            }),
        vscode.workspace.onDidChangeConfiguration((event) => {
            if (event.affectsConfiguration("freya.channel") ||
                event.affectsConfiguration("freya.server")) {
                void restartClient();
            }
        }));
}

export async function deactivate(): Promise<void> {
    if (client !== undefined) {
        await client.stop();
        client = undefined;
    }
}
