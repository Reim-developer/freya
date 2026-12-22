import * as fs from "node:fs";
import * as os from "node:os";
import * as vscode from "vscode";
import {
    LanguageClient,
    LanguageClientOptions,
    ServerOptions,
    TransportKind,
} from "vscode-languageclient/node";
import {
    FreyaChannel,
    parseChannel,
    resolveServer,
    ServerSelection,
} from "./channel";

let client: LanguageClient | undefined;
let restarting = false;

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

function selectServer(): ServerSelection {
    const config = vscode.workspace.getConfiguration("freya");
    return resolveServer({
        channel: parseChannel(config.get<string>("channel", "stable")),
        explicitPath: config.get<string>("server.path", ""),
        stablePath: config.get<string>("server.stablePath", "freya-lsp"),
        nightlyPath: config.get<string>("server.nightlyPath", ""),
        args: config.get<string[]>("server.args", ["--stdio"]),
        platform: process.platform,
        homeDir: os.homedir(),
        freyaHome: process.env["FREYA_HOME"],
        exists: (candidate) => fs.existsSync(candidate),
    });
}

function startClient(): LanguageClient {
    const selection = selectServer();
    const serverOptions: ServerOptions = {
        command: selection.command,
        args: [...selection.args],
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
        void vscode.window.showErrorMessage(
            `FreyaLSP (${selection.channel}) failed to start ` +
            `"${selection.command}": ${detail}. Check ` +
            "freya.channel and the freya.server.* settings.");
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
            await client.stop();
        }
        client = startClient();
    } finally {
        restarting = false;
    }
}

async function selectChannel(): Promise<void> {
    const config = vscode.workspace.getConfiguration("freya");
    const current = parseChannel(
        config.get<string>("channel", "stable"));
    const picked = await vscode.window.showQuickPick(
        [
            {
                label: "stable",
                description: "Released FreyaLSP (freya.server.stablePath)",
                channel: "stable" as FreyaChannel,
            },
            {
                label: "nightly",
                description:
                    "Nightly FreyaLSP (freya.server.nightlyPath, " +
                    "~/.freya/nightly/bin, or freya-lsp-nightly)",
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
            "overrides the channel. Clear it to launch the " +
            `${picked.channel} server.`);
    }
    await restartClient();
}

export function activate(context: vscode.ExtensionContext): void {
    client = startClient();
    context.subscriptions.push(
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
