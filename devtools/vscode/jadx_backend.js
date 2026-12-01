const fs = require("node:fs");
const path = require("node:path");

function resolveJadx(configured, workspace, environment = process.env, adapterDirectory = "") {
    const candidates = [];
    if (configured) {
        if (!path.isAbsolute(configured) && !workspace) throw new Error("Set winand.jadxPath to an absolute directory.");
        candidates.push(path.resolve(workspace || "", configured));
    } else {
        if (adapterDirectory) candidates.push(path.join(adapterDirectory, "jadx"));
        if (environment.JADX_HOME) candidates.push(environment.JADX_HOME);
    }
    for (const root of candidates) {
        const lib = path.join(root, "lib");
        try {
            const jars = fs.readdirSync(lib, { withFileTypes: true });
            if (jars.some(entry => entry.isFile() && /^jadx-(?:cli-.*|.*-all)\.jar$/i.test(entry.name)))
                return path.resolve(root);
        } catch (_) { /* Try the next explicitly supported installation. */ }
    }
    throw new Error("Install the upstream JADX CLI zip and set winand.jadxPath to its extracted directory (containing lib/).");
}

function resolveJava(configured, workspace, environment = process.env, platform = process.platform) {
    const name = platform === "win32" ? "java.exe" : "java";
    const candidates = [];
    if (configured) {
        if (!path.isAbsolute(configured) && !workspace) throw new Error("Set winand.javaPath to an absolute executable path.");
        candidates.push(path.resolve(workspace || "", configured));
    } else {
        if (environment.JAVA_HOME) candidates.push(path.join(environment.JAVA_HOME, "bin", name));
        for (const dir of (environment.PATH || environment.Path || "").split(path.delimiter))
            if (dir && path.isAbsolute(dir)) candidates.push(path.join(dir, name));
    }
    for (const file of candidates) {
        try {
            if (!fs.statSync(file).isFile()) continue;
            fs.accessSync(file, platform === "win32" ? fs.constants.F_OK : fs.constants.X_OK);
            return path.resolve(file);
        } catch (_) { /* Try the next explicitly supported installation. */ }
    }
    throw new Error("Install a compatible Java runtime and configure winand.javaPath or JAVA_HOME.");
}

function jadxArguments(distribution, input, output) {
    if (!path.isAbsolute(distribution) || !path.isAbsolute(input) || !path.isAbsolute(output))
        throw new Error("JADX paths must be absolute.");
    if (!/\.(apk|dex|aab|apks|apkm|xapk|jar|class|aar)$/i.test(input))
        throw new Error("Choose an APK, DEX, app bundle or Java archive.");
    // Invoke the upstream Java entry point directly, never interpolate paths
    // into cmd.exe or a shell. Decompiled lines are not JDWP source locations.
    return ["-Djava.awt.headless=true", "-cp", path.join(distribution, "lib", "*"),
        "jadx.cli.JadxCLI", "--output-dir", output, "--no-res", "--add-debug-lines", input];
}

module.exports = { resolveJadx, resolveJava, jadxArguments };
