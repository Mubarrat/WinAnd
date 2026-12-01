const fs = require("node:fs");
const path = require("node:path");
const vscode = require("vscode");

class WinAndAdapterFactory {
    createDebugAdapterDescriptor(session) {
        const folder = session.workspaceFolder?.uri;
        const configuredPath = vscode.workspace.getConfiguration("winand", folder).get("adapterPath");
        if (!path.isAbsolute(configuredPath) && !folder) {
            throw new Error("Open the WinAnd workspace or set winand.adapterPath to an absolute path.");
        }

        const executable = path.isAbsolute(configuredPath)
            ? configuredPath
            : path.resolve(folder.fsPath, configuredPath);
        if (!fs.existsSync(executable)) {
            throw new Error("Build winand_devtools_adapter or set winand.adapterPath. Missing " + executable);
        }
        return new vscode.DebugAdapterExecutable(executable);
    }
}

async function showInspection(data) {
    const document = await vscode.workspace.openTextDocument({ language: "json", content: JSON.stringify(data, null, 2) });
    await vscode.window.showTextDocument(document, { preview: true });
}

async function inspectSession() {
    const session = vscode.debug.activeDebugSession;
    if (!session || session.type !== "winand") {
        vscode.window.showErrorMessage("Start or attach a WinAnd debug session first. For independent inspection use winand_devtools_inspect.exe.");
        return;
    }
    const choices = [
        { label: "Application", command: "winand/inspectApp" },
        { label: "Process and threads", command: "winand/inspectProcess" },
        { label: "Windows", command: "winand/inspectWindows" },
        { label: "Guest VFS mounts", command: "winand/inspectVfs" },
        { label: "Browse guest directory", command: "winand/inspectVfsDirectory" },
        { label: "Loaded modules", command: "modules" },
        { label: "Loaded sources", command: "loadedSources" },
        { label: "Search symbols (native stop required)", command: "winand/symbols" },
        { label: "Start performance profile", command: "winand/profileStart" },
        { label: "Read profile page", command: "winand/profileRead" },
        { label: "Stop profile", command: "winand/profileStop" }
    ];
    const choice = await vscode.window.showQuickPick(choices, { placeHolder: "WinAnd DevTools" });
    if (!choice) return;
    const args = {};
    try {
        if (choice.command === "winand/symbols") {
            const result = await session.customRequest("modules", { startModule: 0, moduleCount: 512 });
            const module = await vscode.window.showQuickPick((result.modules || []).map(entry => ({ label: entry.name, description: entry.symbolStatus, detail: entry.path, id: entry.id })), { placeHolder: "Select loaded module" });
            if (!module) return;
            args.module = module.id;
            const filter = await vscode.window.showInputBox({ prompt: "Symbol-name substring (empty for all)" });
            if (filter === undefined) return;
            args.filter = filter;
            const offset = await vscode.window.showInputBox({ prompt: "Symbol offset (page size 64)", value: "0", validateInput: v => /^\d+$/.test(v) && Number(v) <= 1000000 ? undefined : "Enter an offset from 0 to 1000000" });
            if (offset === undefined) return;
            args.offset = Number(offset);
        } else if (choice.command === "winand/inspectVfsDirectory") {
            const guest = await vscode.window.showInputBox({ prompt: "Absolute guest directory", value: "/system" });
            if (guest === undefined) return;
            args.guest = guest;
            const offset = await vscode.window.showInputBox({ prompt: "Directory entry offset (page size 100)", value: "0", validateInput: v => /^\d+$/.test(v) && Number(v) <= 1000000 ? undefined : "Enter an offset from 0 to 1000000" });
            if (offset === undefined) return;
            args.offset = Number(offset);
        } else if (choice.command === "winand/profileStart") {
            const interval = await vscode.window.showInputBox({ prompt: "Sampling interval in milliseconds", value: "500", validateInput: v => /^\d+$/.test(v) && Number(v) >= 100 && Number(v) <= 60000 ? undefined : "Enter 100 to 60000" });
            if (interval === undefined) return;
            args.intervalMs = Number(interval);
            // Default profiling does not suspend the application. The CLI can
            // explicitly request wall-clock instruction-pointer sampling.
        } else if (choice.command === "winand/profileRead" || choice.command === "winand/profileStop") {
            const offset = await vscode.window.showInputBox({ prompt: "Sample offset (see nextOffset from previous page)", value: "0", validateInput: v => /^\d+$/.test(v) && Number(v) <= 100000000 ? undefined : "Enter an offset from 0 to 100000000" });
            if (offset === undefined) return;
            args.offset = Number(offset);
        }
        const data = await session.customRequest(choice.command, args);
        await showInspection(data);
    } catch (error) {
        vscode.window.showErrorMessage("WinAnd inspection: " + (error?.message || String(error)));
    }
}

function activate(context) {
    context.subscriptions.push(
        vscode.commands.registerCommand("winand.pickExecutable", async () => {
            const files = await vscode.window.showOpenDialog({
                canSelectMany: false,
                filters: { "Windows executables": ["exe"] }
            });
            return files?.[0].fsPath;
        }),
        vscode.commands.registerCommand("winand.inspectSession", inspectSession),
        vscode.debug.registerDebugConfigurationProvider("winand", {
            resolveDebugConfiguration(folder, config) {
                if (config.noDebug === undefined) config.noDebug = config.debugNative === false;
                if (config.stopOnEntry === undefined) config.stopOnEntry = false;
                if (config.sourcePaths === undefined && folder) config.sourcePaths = [folder.uri.fsPath];
                return config;
            },
        }),
        vscode.debug.registerDebugAdapterDescriptorFactory("winand", new WinAndAdapterFactory())
    );
}

module.exports = { activate };
