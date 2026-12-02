const fs = require("node:fs");
const path = require("node:path");
const vscode = require("vscode");
const { execFile } = require("node:child_process");
const { promisify } = require("node:util");
const execute = promisify(execFile);
let adapterOutput;
const { resolveJadx, resolveJava, jadxArguments } = require("./jadx_backend");

class WinAndAdapterFactory {
    async createDebugAdapterDescriptor(session) {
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
        // The installed extension and the native adapter are separate build
        // products. Never silently start an adapter from an older protocol.
        let version;
        try {
            const result = await execute(executable, ["--version"], { timeout: 5000, windowsHide: true, maxBuffer: 4096 });
            version = result.stdout.trim();
        } catch (_) {
            throw new Error("Outdated or invalid WinAnd adapter: " + executable + ". Rebuild winand_devtools_adapter and restart the debug session.");
        }
        if (version !== "winand-devtools-adapter protocol=4") {
            throw new Error("Incompatible WinAnd adapter: " + executable + " (" + version + "). Rebuild the adapter from this workspace.");
        }
        adapterOutput?.appendLine(version + " | " + executable);
        adapterOutput?.appendLine("Modified: " + fs.statSync(executable).mtime.toISOString());
        const worker = path.join(path.dirname(executable), "llvm", "bin", "lldb-dap.exe");
        if (!fs.existsSync(worker)) throw new Error("WinAnd's private LLDB is missing. Rebuild winand_devtools_adapter; CMake stages it automatically.");
        adapterOutput?.appendLine("WinAnd native engine: " + worker);
        return new vscode.DebugAdapterExecutable(executable, [], {
            env: {
                ...process.env,
                LLDB_USE_NATIVE_PDB_READER: process.env.LLDB_USE_NATIVE_PDB_READER ?? "1"
            }
        });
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
        { label: "Backend information", command: "winand/backendInfo" },
        { label: "Application", command: "winand/inspectApp" },
        { label: "Process and threads", command: "winand/inspectProcess" },
        { label: "Windows", command: "winand/inspectWindows" },
        { label: "Guest VFS mounts", command: "winand/inspectVfs" },
        { label: "Browse guest directory", command: "winand/inspectVfsDirectory" },
        { label: "Loaded modules", command: "modules" },
        { label: "Start performance profile", command: "winand/profileStart" },
        { label: "Read profile page", command: "winand/profileRead" },
        { label: "Stop profile", command: "winand/profileStop" }
    ];
    const choice = await vscode.window.showQuickPick(choices, { placeHolder: "WinAnd DevTools" });
    if (!choice) return;
    const args = {};
    try {
        if (choice.command === "winand/inspectVfsDirectory") {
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

async function decompilePackage(context, createIndex = false) {
    if (!vscode.workspace.isTrusted) {
        vscode.window.showErrorMessage("Trust this workspace before running external analysis tools.");
        return;
    }
    const files = await vscode.window.showOpenDialog({
        canSelectMany: false,
        filters: { "Android and Java bytecode": ["apk", "dex", "aab", "apks", "apkm", "xapk", "jar", "class", "aar"] }
    });
    if (!files?.length) return;
    const input = files[0].fsPath;
    const folder = vscode.workspace.getWorkspaceFolder(files[0]) || vscode.workspace.workspaceFolders?.[0];
    const config = vscode.workspace.getConfiguration("winand", folder?.uri);
    const workspace = folder?.uri.fsPath;
    let output;
    try {
        const adapter = config.get("adapterPath");
        const adapterDirectory = path.isAbsolute(adapter) ? path.dirname(adapter) : workspace ? path.dirname(path.resolve(workspace, adapter)) : "";
        const jadx = resolveJadx(config.get("jadxPath"), workspace, process.env, adapterDirectory);
        const java = resolveJava(config.get("javaPath"), workspace);
        if (!fs.statSync(input).isFile()) throw new Error("Input must be a regular file.");
        const root = path.join((context.storageUri || context.globalStorageUri).fsPath, "decompiled");
        fs.mkdirSync(root, { recursive: true });
        output = fs.mkdtempSync(path.join(root, "jadx-"));
        const args = createIndex
            ? ["-Djava.awt.headless=true", "-cp", path.join(jadx, "lib", "*"), "--source", "17",
                path.join(context.extensionPath, "JadxSourceIndex.java"), input, output]
            : jadxArguments(jadx, input, output);
        await vscode.window.withProgress({ location: vscode.ProgressLocation.Notification,
            title: createIndex ? "WinAnd: Building JADX debug source index" : "WinAnd: Decompiling package with JADX", cancellable: true }, async (_progress, token) => {
            const controller = new AbortController();
            const subscription = token.onCancellationRequested(() => controller.abort());
            try {
                if (token.isCancellationRequested) controller.abort();
                const result = await execute(java, args, { windowsHide: true, shell: false,
                    cwd: output, timeout: 600000, maxBuffer: 4 * 1024 * 1024, signal: controller.signal });
                adapterOutput?.appendLine(result.stdout + result.stderr);
            } finally { subscription.dispose(); }
        });
        if (createIndex) {
            const index = path.join(output, "winand-jadx-index.tsv");
            if (!fs.existsSync(index)) throw new Error("JADX did not produce an index.");
            const action = await vscode.window.showInformationMessage("JADX read-only source index created: " + index, "Copy index path");
            if (action === "Copy index path") await vscode.env.clipboard.writeText(index);
            return;
        }
        const action = await vscode.window.showInformationMessage(
            "JADX output is reconstructed source, not verified original debug source. Saved to " + output,
            "Reveal output");
        if (action === "Reveal output") await vscode.commands.executeCommand("revealFileInOS", vscode.Uri.file(output));
    } catch (error) {
        adapterOutput?.appendLine(String(error?.stderr || error?.message || error).slice(0, 16384));
        vscode.window.showErrorMessage("WinAnd JADX: " + (error?.code === "ABORT_ERR" ? "Cancelled" : String(error?.message || error).split("\n")[0]) +
            (output ? ". Partial output, if any: " + output : ""));
    }
}

function activate(context) {
    adapterOutput = vscode.window.createOutputChannel("WinAnd Adapter");
    context.subscriptions.push(adapterOutput,
        vscode.commands.registerCommand("winand.pickExecutable", async () => {
            const files = await vscode.window.showOpenDialog({
                canSelectMany: false,
                filters: { "Windows executables": ["exe"] }
            });
            return files?.[0].fsPath;
        }),
        vscode.commands.registerCommand("winand.inspectSession", inspectSession),
        vscode.commands.registerCommand("winand.decompilePackage", () => decompilePackage(context)),
        vscode.commands.registerCommand("winand.buildJadxIndex", () => decompilePackage(context, true)),
        vscode.debug.registerDebugConfigurationProvider("winand", {
            resolveDebugConfiguration(folder, config) {
                if (config.stopOnEntry === undefined) config.stopOnEntry = false;
                if (config.javaSourcePaths === undefined && folder) config.javaSourcePaths = [folder.uri.fsPath];
                if (config.debuggerRoot === undefined && folder) config.debuggerRoot = folder.uri.fsPath;
                // Obsolete settings must never select the removed native backend.
                delete config.nativeBackend;
                delete config.mixedDebug;
                delete config.debugNative;
                return config;
            },
        }),
        vscode.debug.registerDebugAdapterDescriptorFactory("winand", new WinAndAdapterFactory())
    );
}

module.exports = { activate };
