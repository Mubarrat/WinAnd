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

function activate(context) {
    context.subscriptions.push(
        vscode.commands.registerCommand("winand.pickExecutable", async () => {
            const files = await vscode.window.showOpenDialog({
                canSelectMany: false,
                filters: { "Windows executables": ["exe"] }
            });
            return files?.[0].fsPath;
        }),
        vscode.debug.registerDebugConfigurationProvider("winand", {
            resolveDebugConfiguration(_folder, config) {
                if (config.noDebug === undefined) config.noDebug = config.debugNative === false;
                if (config.stopOnEntry === undefined) config.stopOnEntry = false;
                return config;
            },
        }),
        vscode.debug.registerDebugAdapterDescriptorFactory("winand", new WinAndAdapterFactory())
    );
}

module.exports = { activate };
