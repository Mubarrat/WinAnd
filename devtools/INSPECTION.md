# WinAnd DevTools inspection

The adapter and the standalone inspector share a native inspection library. The
VS Code command `WinAnd: Open DevTools Inspector` exposes the adapter's inspection
requests as JSON. No additional Java debugging listener is required.

## Source and variable resolution

Use `sourcePaths` for source roots and `sourceFileMap` for known build-machine
paths. For example:

```json
{
    "sourcePaths": ["${workspaceFolder}"],
    "sourceFileMap": { "F:/build/WinAnd": "${workspaceFolder}" }
}
```

Automatically relocated source candidates must have a matching recorded checksum.
Ambiguous paths are not silently chosen. A source breakpoint can have multiple
native addresses in different functions or modules. Locals and hover share a
selection policy: duplicate records are consolidated and conflicting live
locations are reported as ambiguous. Read-only paths include member access,
pointer dereference and array indexing; arbitrary C++/Java execution is not
implemented. Optimized and inlined locals can remain unavailable.

## Standalone inspector

From the build's `devtools/bin` directory, for example:

```powershell
.\winand_devtools_inspect.exe process 1234
.\winand_devtools_inspect.exe windows 1234
.\winand_devtools_inspect.exe modules 1234
.\winand_devtools_inspect.exe vfs 1234
.\winand_devtools_inspect.exe vfs-list 1234 /system
.\winand_devtools_inspect.exe app C:\apps\example.exe
.\winand_devtools_inspect.exe profile 1234 15 500
.\winand_devtools_inspect.exe ip-profile 1234 15 500
```

Profiles contain process CPU, memory and I/O counters and per-thread deltas. CPU
percent uses one logical core as 100%. The optional IP mode briefly suspends
individual threads to read their instruction pointers; it is wall-clock sampling,
not CPU-weighted stack profiling. It can perturb execution. No Java stack, GC or
allocation profiling is provided. Profile output is JSON lines; the in-session
ring is bounded. Module and package inspections do not execute the target.

VFS snapshots require `WINAND_DEVTOOLS_INSPECT=1` in the target's environment
before it starts; the debugger launch enables this unless explicitly disabled.
The runtime publishes configured roots and bind mounts using a versioned local
shared-memory record. The inspector reads bounded directory metadata without
following reparse points; virtual device/proc contents and open descriptors are
not implemented. This is same-user diagnostic telemetry, not a trust boundary.
Window inspection reports Win32 top-level windows, not an Android view tree.
The package inspector reports embedded package names/sizes, not full manifest
or resource decoding. Loaded symbol enumeration is bounded and requires a
stopped native debug session. The standalone modules command reports PE modules.

## Design and validation

The original implementation follows documented concepts from GDB source-path
substitution and lexical scopes, LLDB source maps and expression inspection,
Microsoft DbgHelp line enumeration/checksums, and async-profiler's distinction
between CPU and wall-clock profiles. No third-party implementation was imported.

Portable tests cover local selection, value paths, source roots and CodeView
locations in a compiler-generated PDB. Windows-only tests cover inspection,
shared VFS snapshots and hover consistency; these require execution on Windows.
Cross-JNI stepping, unified Java/native stacks, coordinated suspension, DWARF
unwinding, ART JIT debugging, full expression evaluation and Natvis remain
separate unfinished work. ART Activity startup and mixed-mode verification
remain runtime prerequisites.
