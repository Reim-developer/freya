import * as vscode from "vscode";
import {
    LanguageClient,
    LanguageClientOptions,
    ServerOptions,
    TransportKind,
} from "vscode-languageclient/node";

let client: LanguageClient | undefined;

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

function startClient(): LanguageClient {
    const config = vscode.workspace.getConfiguration("freya");
    const command = config.get<string>("server.path", "freya-lsp");
    const args = config.get<string[]>("server.args", ["--stdio"]);
    const serverOptions: ServerOptions = {
        command,
        args,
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
    void next.start();
    return next;
}

export function activate(context: vscode.ExtensionContext): void {
    client = startClient();
    context.subscriptions.push(
        vscode.commands.registerCommand("freya.restartServer",
            async () => {
                if (client !== undefined) {
                    await client.stop();
                }
                client = startClient();
            }));
}

export async function deactivate(): Promise<void> {
    if (client !== undefined) {
        await client.stop();
        client = undefined;
    }
}
