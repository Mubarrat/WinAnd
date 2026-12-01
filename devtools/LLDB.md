# WinAnd unified debugger migration

One public DAP endpoint and one VS Code debugger type (`winand`). Native debug
operations go to the bundled LLDB worker. Managed operations use WinAnd's JDWP
client; process profiling and VFS, window, package and module inspection stay
in the WinAnd broker. The old DbgHelp/native debugging engine is no longer
linked into the production adapter. Its files and old test cases remain in the
repository until the migration can be validated and obsolete code removed.

## Build

```powershell
cmake --preset ninja-clang-cl-debug
cmake --build --preset build-ninja-clang-debug
```

No system LLDB installation, PATH change, separate VS Code LLDB extension or
`winand.lldbPath` setting is needed. The build downloads a pinned official
Windows x64 LLVM 21.1.8 archive (~899 MiB), verifies SHA-256, caches it, and
extracts the private distribution beside the adapter. The same staging target
fetches the pinned CPython 3.10.11 x64 embeddable ZIP (~8.2 MiB) and puts its DLL,
standard library and isolated import configuration beside `lldb-dap.exe`.
No system Python or PATH configuration is required. It also stages JADX
1.5.3 (~111 MiB). Source licenses and notices are verified and staged. The
first build requires network access and several GiB of storage. Subsequent
builds reuse the staged distribution. `WINAND_DEVTOOLS_DOWNLOAD_CACHE` can
point at a shared cache; `WINAND_DEVTOOLS_OFFLINE=ON` requires the verified
archives and release-specific license/notice files to already be present.
`WINAND_DEVTOOLS_STAGE_JADX=OFF` omits optional decompilation tooling. The
`WINAND_BUILD_DEVTOOLS=OFF` root option omits the tools entirely. No installer
is executed. The `--lldb` adapter flag is retained solely as an internal mock
worker test override; ordinary debug sessions locate the bundled executable.

## Missing Python DLL or LLDB startup errors

Rebuild `winand_devtools_lldb_stage` (close any live debug sessions first):

```powershell
cmake --build --preset build-ninja-clang-debug --target winand_devtools_lldb_stage
cmake --build --preset build-ninja-clang-debug
& "build/winand/devtools/bin/llvm/bin/lldb.exe" --version
ctest --test-dir build/winand -R "winand_devtools.lldb_native" --output-on-failure
```

The broker reports Windows worker exit codes in stderr instead of allowing a
missing-dependency dialog to block the debug session. `0xc0000135` indicates a
missing DLL. The full runtime, rather than a DLL copied from an arbitrary Python
installation, is needed for LLDB's Python-based formatters. Python 3.10.11 is
an interim compatibility pin, not a current security-patched Python release.

## Launch

```json
{
    "name": "WinAnd: Debug",
    "type": "winand",
    "request": "launch",
    "program": "${command:winand.pickExecutable}",
    "stopOnEntry": false
}
```

The adapter automatically creates a private, PID-checked loopback JDWP
listener for launches (not noDebug or attach), injects the endpoint into
WinAnd's existing ART startup option, and enables VFS inspection. No user
Java port is needed. LLDB alone owns the Windows native debug connection.
Native and Java references are assigned collision-free public DAP IDs;
thread lists are combined and Java source breakpoints, line/instruction
stepping, local inspection, primitive local edits, object expansion, simple
expressions and uncaught exceptions are handled in the same endpoint.
`sourceFileMap` is converted to LLDB's `sourceMap`; `javaSourcePaths` identifies
original Java sources. No Java source is fabricated if no unique file exists.
`debuggerRoot` sets LLDB's working directory only. Do not infer a source map
from the workspace path. For relocated builds supply an explicit `sourceFileMap`
using the original recorded build directory as the key. For local builds omit
`sourcePath` and `sourceMap` unless the PDB actually contains relative paths.
An unresolved breakpoint in a DLL is normal until the DLL is loaded; inspect
`image list -f`, `image list -s` and `breakpoint list -v` if it stays unresolved.

## Native Just My Code and All Code

Both launch and attach accept `justMyCode` (default `true`). The two initial
VS Code configurations use the same adapter, LLDB and JDWP. Set it to `false`
to include CRT, STL and no-debug-info code in LLDB's source stepping policy.
Instruction steps and explicit breakpoint, exception and pause stops are never
filtered or automatically resumed by the broker. Native stack frames are not
removed or renumbered; Just My Code marks external frames as subtle. This is
LLDB's stepping policy, not a guarantee of exact Visual Studio Just My Code
semantics or cross-JNI stepping. Java stepping retains the JDWP implementation.
`preRunCommands` can explicitly override the defaults.

Missing source paths are checked against the filesystem before being returned
as native stack-frame sources. The broker preserves frame IDs and instruction
addresses and presents missing sources as unavailable, allowing VS Code's
**Open Disassembly View** on frames with an instruction pointer. Real paths
already returned by LLDB, explicit `sourceFileMap` mappings, and valid LLDB
source references are preserved. This does not reverse-map the workspace to `.`.

Installed sources are discovered once per session from `VCToolsInstallDir`,
`VSINSTALLDIR`, `WindowsSdkDir`, standard Program Files directories, and
best-effort Visual Studio Setup instance metadata (for custom installations).
`externalSourceRoots` can supply additional absolute MSVC toolset or SDK
Include/Source version roots. Searches use bounded, known CRT/STL/SDK layouts;
there is no recursive drive scan or arbitrary basename fallback. The adapter
reports candidates once per missing recorded path and exposes them through
`winand/sourceCandidates` with `{ "path": "<recorded path>" }`.

LLDB 21's native DAP stack frames do not supply PDB source checksums. A candidate
is therefore not proof of the matching source revision. By default missing
source paths remain unavailable until an explicit, correct `sourceFileMap` is
provided. With `allowUnverifiedExternalSources: true` the adapter may show a
unique installed candidate for browsing, clearly marked unverified; ambiguous
candidates remain unavailable. This option does not modify LLDB's source map or
promise valid breakpoint binding in that candidate. Use an exact-version
explicit map when debugging that source. For example, select the actual installed
matching CRT version and map the recorded `.../vcstartup/src` directory to the
local directory containing `startup/exe_common.inl`. No MSVC or SDK source is
redistributed by DevTools.

## JADX reconstructed sources

JADX is not the live debugger. Use **WinAnd: Build JADX Debug Source Index**
with the same APK/DEX being debugged, using a JDK 17+ (JAVA_HOME, PATH or
`winand.javaPath`). The helper reads the official API's line mappings, saves
reconstructed text and writes a bounded TSV index. Add the returned path to
`javaDecompiledIndex` in launch.json. When original Java sources are missing,
WinAnd can expose an unambiguous original-to-reconstructed line mapping as a
read-only DAP source reference. Ambiguous mappings are not guessed. Breakpoints
in these reconstructed sources are deliberately unverified: the index does
not prove that the loaded class came from that exact DEX, and an original line
can correspond to multiple instructions. Native/JDWP debugging does not
require JADX or Java installed on the host. Only the JADX helper needs a JDK.

## Current limitations and validation

This is an initial mixed-session migration, not production certification. Native
Windows stops freeze the in-process JDWP transport. A dedicated managed worker
serializes JDWP requests and suspends their deadlines during a known native stop;
LLDB events and native execution requests remain responsive. This does not cure
ART-internal hangs or make the transport runnable during a Windows stop. Java suspension counts
are independent of native stops and are not a unified OS/JVM suspension model.
Physical thread correlation, cross-JNI stepping, unified call stacks, manually
mapped guest ELF module registration and ART JIT support remain unfinished.
Existing-process attach is native-only unless the runtime already supports a
future cooperative managed attachment mechanism. Restart is not advertised
until the private endpoint can be recreated reliably. Java function and field
watchpoints (available in the prior adapter) are not yet routed by the new
broker. Old legacy-specific DAP tests are retained in source but are no longer
registered against the new wire schema. Actual native source, mock-worker,
managed live, optional staged ART and portable dependency/identity tests are
registered. Windows real-LLDB execution and staged ART integration must pass
before retiring the legacy source files and declaring production readiness.

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for licensing and
redistribution caveats. The original WinAnd integration does not import
third-party implementation source.

### Startup and diagnostic output

Structured `WINAND_DIAGNOSTIC` records are formatted for the console, with the
last 64 parsed records available via the `winand/diagnostics` custom request.
Ordinary application output and LLDB errors are preserved. Normal ART launch
performs real ELF relocation validation without the former separate import
audits, and no longer constructs a second system package or probes resource
strings. Debug and RelWithDebInfo builds disable identical COMDAT folding to
preserve native source identity. Rebuild the debuggee and its matching PDBs
after changing the linker options. Source remapping does not repair mismatched
source revisions or incomplete compiler debug information.

The runtime still cannot launch an Android Activity and destroys the VM at the
end of its current startup implementation. Automatic cross-JNI stepping is
not implemented: it needs ART thread-to-Windows-thread correlation, executable
JNI transition metadata, and a coordinated suspension/step protocol.
