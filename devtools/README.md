# WinAnd Developer Tools

The protocol adapter is the active DevTools build. Start it as a child
process from a DAP client or test harness, with stdin and stdout connected
to pipes. It uses the packaged EXE's normal launch path and consumes its
stdout and stderr. Runtime investigation uses the packaged EXE?s normal launch path.

The main CMake build places winand_devtools_adapter.exe in
build/winand/devtools/bin. The WinUI workbench sources are archived in
archive/winui.

## VS Code

Build the headless adapter in the main CMake build. Package and install
the workspace extension from the repository root using the VS Code
Extension Manager CLI (`vsce`).

    Push-Location devtools/vscode
    vsce package --no-dependencies --allow-missing-repository --skip-license -o ../../build/winand/devtools/bin/winand-debug.vsix
    Pop-Location
    code --install-extension build/winand/devtools/bin/winand-debug.vsix
    code .

If the workspace was already open, run **Developer: Reload Window**.
Use extension version 0.0.5 or newer so VS Code activates the adapter
when it resolves a WinAnd launch. Select **WinAnd: Launch diagnostics**
in Run and Debug and press F5. Pick the packaged WinAnd EXE. The Debug Console shows the
live launch output, including the structured startup diagnostics. To pin a
specific package, set the launch configuration's program to its path.

Set winand.adapterPath in VS Code settings if you use a different build
directory. Relative paths are evaluated from the workspace root.
This configuration uses DAP diagnostic launch mode.

The workspace uses one WinAnd DAP configuration. F5 enables native
debugging by default and skips the Windows loader stop after configuration.
Set stopOnEntry to true to inspect the loader. Set debugNative to false for a diagnostics-only
launch. For a direct DAP client, send launch with noDebug set to
false. The adapter stops at the Windows loader breakpoint and supports
continuing the target. While stopped, request a native stack trace or set
the stepping granularity to instruction to single-step. Stack frames are
reported as addresses and use the Windows unwinder when available.
The adapter supports one hardware instruction breakpoint on the stopped
native thread. Send setInstructionBreakpoints with an absolute hexadecimal
instructionReference. An empty list clears it. While stopped, the adapter
also accepts one native source breakpoint through setBreakpoints. It
resolves an exact executable source line through a loaded PDB and removes
the source breakpoint after the first hit. Breakpoints sent during startup
remain pending until the loader stop or a subsequent DLL load supplies
the matching PDB.

The main CMake build stages x64 LLVM-C.dll beside the adapter when the
LLVM toolchain supplies it. Set WINAND_LLVM_DECODER at configure time to
stage a different copy. The adapter loads the sibling DLL by default,
with WINAND_LLVM_DISASSEMBLER available as a runtime override. The DAP
disassemble request decodes instructions from the stopped process using
the hexadecimal instructionPointerReference in a native stack frame.
The adapter currently supports bounded forward disassembly.

The Debug Console formats runtime diagnostic records as readable messages.
Session queries and JSON exports retain the original structured fields.

## Headless protocol

The adapter defaults to DAP over stdin and stdout. A parent process can
spawn the adapter without arguments and exchange Content-Length-framed
messages over its pipes.

To connect a separate local client, start the same adapter with
`--tcp PORT`. For example, run `winand_devtools_adapter.exe --tcp 4711`
and connect to 127.0.0.1:4711. Use port 0 to let Windows choose a port.
Read the bound port from stderr. TCP mode serves one client per adapter
process, uses the same DAP framing, and leaves stdout empty. The listener
binds only to IPv4 loopback.


Run winand_devtools_adapter.exe from the same output directory. The adapter
reads UTF-8 DAP messages framed with Content-Length on stdin and sends
responses and events on stdout. It supports initialize, configurationDone, disconnect, and the
WinAnd-specific request winand/readLaunchLog after initialization.
Pass the log file as arguments.path. The response contains body.text.

The WinAnd-specific request **winand/readLaunchEvents** accepts the same path
and an optional zero-based arguments.offset. It returns up to 200 events with
source line, message, stage, and a failure flag. The response also includes
totalEvents and offset, plus firstFailureIndex and nextOffset when applicable.
Use nextOffset to page through a saved capture in order.

For a diagnostic launch, send launch with arguments.program set to the path
of the packaged EXE and noDebug set to true. The adapter emits initialized
after initialize, then process, output, exited, and terminated for the launch.
Use winand/readLiveOutput to reread buffered output by byte offset. Stop
terminates the executable created by this adapter session. Disconnect
releases any Java suspension requested by the adapter and closes the
connection to the attached VM.

The top native stack frame exposes a Registers scope. Watch expressions
such as $rip and $rsp read registers in that frame.

Send **winand/readSessionEvents** to read structured events from the current
launch while it runs or after it terminates. Pass the returned `nextOffset`
as `arguments.offset` to read subsequent pages, up to 200 events per response.
Each record carries a sequence, UTC timestamp, Windows process and thread IDs,
stage, and severity. ELF import failures also identify the requesting module
and unresolved symbol. The response includes the session ID, event count,
capture truncation flag, and exit code when available.

Read `firstFailure` in a session response to identify the earliest
recorded error and its sequence and thread. It is null when the capture
contains no error event. Send `winand/exportSession` with `arguments.path`
to save the current bounded capture as JSON, including all recorded events,
session metadata, and the truncation flag. A running session exports a
snapshot.

The winand_devtools.dap_session test runs a child executable through the
adapter and verifies framing, streamed output, and exit status. The same
test runner accepts a packaged executable as its second argument and an
expected event name as its optional third argument. Before creating the VM,
the runtime checks the framework dependency graph and reports unresolved
symbols with their requesting modules under the framework.imports stage.

Send winand/jdwpVersion with arguments.port to query an existing JDWP
endpoint on 127.0.0.1. The response contains the VM description, JDWP major
and minor versions, VM version, and VM name.

Send winand/attachJava with arguments.port to keep a local JDWP session
open. Then send winand/suspendJava or winand/resumeJava to control the
attached VM. These requests can coexist with a native launch in the same
adapter process. Coordinated stops and mixed stack frames remain pending.

Set javaPort on a WinAnd launch request to opt into ART agent startup.
WinAnd passes the staged JVMTI plugin and JDWP socket agent to ART, with
suspend disabled and the listener restricted to 127.0.0.1. Use
winand/jdwpVersion to check whether the endpoint responds before attaching.
A packaged Breezy Weather launch returned JDWP 1.8 and reported the VM
name Dalvik through the headless adapter.

Use winand/javaThreads to enumerate JDWP thread IDs. Suspend the VM
before calling winand/javaStack with a hexadecimal threadId. Frames include
the JDWP reference type, method, and bytecode index.

Java breakpoints, Java stepping, and the loopback HTTP API are pending.

## GUI Notice

(GUI for devtools is postponed, we couldn't come to any final decision about what to use to make GUI)


## Mixed debugging

The target is one IDE session with DAP as the client-facing protocol. A
Java backend will communicate with ART over JDWP. A separate native backend
will handle Windows and guest ELF execution, registers, and native symbols.

The adapter must correlate host and guest threads before combining stop or
stack information from both backends. Start with backend-specific stack
frames and breakpoints in one session. Combine frames across JNI boundaries
only when unwind information establishes the transition. Until both backends
can coordinate their stop state, report which backend stopped and whether
other threads are still running.

The adapter can inspect native and Java stacks independently. Mixed debugging still needs thread correlation, coordinated stops, and cross-JNI stack unwinding.

- [Microsoft Debug Adapter Protocol specification](https://microsoft.github.io/debug-adapter-protocol/specification)
- [Oracle Java Debug Wire Protocol specification](https://docs.oracle.com/javase/8/docs/technotes/guides/jpda/jdwp-spec.html)
