const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { resolveJadx, resolveJava, jadxArguments } = require("../vscode/jadx_backend");

const root = fs.mkdtempSync(path.join(os.tmpdir(), "winand-jadx-"));
try {
    const distribution = path.join(root, "JADX tools");
    const lib = path.join(distribution, "lib");
    fs.mkdirSync(lib, { recursive: true });
    assert.throws(() => resolveJadx(distribution, root), /Install/);
    fs.writeFileSync(path.join(lib, "jadx-1.5.7-all.jar"), "fixture");
    assert.equal(resolveJadx(distribution, root), distribution);
    assert.equal(resolveJadx("", root, { JADX_HOME: distribution }), distribution);
    const bin = path.join(root, "jdk", "bin");
    fs.mkdirSync(bin, { recursive: true });
    const java = path.join(bin, process.platform === "win32" ? "java.exe" : "java");
    fs.writeFileSync(java, "fixture", { mode: 0o700 });
    assert.equal(resolveJava("", root, { JAVA_HOME: path.dirname(bin) }), java);
    assert.equal(resolveJava("", root, { PATH: bin }), java);
    assert.throws(() => resolveJava("missing", root), /compatible Java runtime/);
    const input = path.join(root, "a & b.apk"), output = path.join(root, "out");
    const args = jadxArguments(distribution, input, output);
    assert.equal(args[2], path.join(lib, "*"));
    assert.equal(args[3], "jadx.cli.JadxCLI");
    assert.equal(args.at(-1), input);
    assert.equal(args[args.indexOf("--output-dir") + 1], output);
    assert(args.includes("--add-debug-lines"));
    assert.throws(() => jadxArguments(distribution, "relative.apk", output), /absolute/);
    assert.throws(() => jadxArguments(distribution, path.join(root, "app.exe"), output), /Choose/);
    console.log("JADX backend configuration tests passed");
} finally { fs.rmSync(root, { recursive: true, force: true }); }
