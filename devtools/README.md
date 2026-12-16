# WinAnd Developer Tools

The protocol adapter is the active DevTools build. Start it as a child
process from a DAP client or test harness, with stdin and stdout connected
to pipes. It uses the packaged EXE's normal launch path and consumes its
stdout and stderr, so diagnostics follow the same startup path as a normal
packaged launch.

The main CMake build places winand_devtools_adapter.exe in
build/winand/devtools/bin. The WinUI workbench sources are archived in
archive/winui.

Prepared syscall images retain original ELF addresses and debug mapping paths.
Disassembly of a loaded prepared syscall shows `ud2` where the original ELF
contains `syscall`. Only registered guest addresses are dispatched by the
runtime. See the [native translation design](../docs/design/1-AOT-Translation.md).
The supported Binder transport subset and remaining broker limitations are
documented in the [NT namespace and Binder design](../docs/design/2-nt-namespace-binder.md).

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

The workspace uses one WinAnd DAP configuration. F5 enables native and
Java debugging by default and skips entry stops after configuration.
Set stopOnEntry to true to inspect the Windows loader and Java VM start.
Set debugNative to false for diagnostics-only launch, or mixedDebug to
false for native-only debugging. For direct DAP clients, use noDebug: false.
The adapter supports source and instruction stepping, native stack traces,
registers, and PDB-backed local variables. Source breakpoints are persistent;
pending breakpoints bind when an exact matching PDB is loaded. Set symbolPath
for additional symbol search directories. The native hardware instruction
breakpoint uses an absolute hexadecimal instructionReference; an empty
setInstructionBreakpoints list clears it. The default uncaught exception
filter stops on Windows second-chance exceptions and uncaught Java exceptions.
Enable **Caught Java exceptions** in the VS Code Breakpoints panel to pause
on exceptions handled during startup, including class initializer failures
handled before the VM shuts down.
In the Breakpoints panel, enable **Java exception classes** and use
**Edit Condition** to enter a comma-separated list, such as
`java.lang.ExceptionInInitializerError, java.lang.UnsatisfiedLinkError`.
JVM class signatures such as `Ljava/lang/NoClassDefFoundError;` also work.
The filter matches exact classes whether caught or uncaught. An empty list
adds no exception stops.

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

The winand_devtools_dap_tests executable is a native C++20 test runner. CTest
runs it over stdio and TCP for diagnostics, native instruction/source stepping,
PDB and locals, termination, exception filtering and simulated JDWP traffic.
It also accepts a packaged executable as its second argument and an expected
event name as an optional positional argument. No Python interpreter is needed
for DevTools tests. Run `ctest --test-dir build/winand -C Debug -R winand_devtools --output-on-failure`.
If a JDK is installed, CMake also builds `winand_devtools_jdwp_live_tests` and
Java debuggee fixtures; it verifies actual reverse attachment, stepping,
objects, arrays and uncaught exceptions. Set `WINAND_ART_TEST_PROGRAM` at
configure time to enable the separate packaged ART startup/attach test.
Before creating the VM, the runtime checks the framework dependency graph and
reports unresolved symbols under the framework.imports stage.
When `WINAND_ART_TEST_PROGRAM` points to a packaged app, CTest also registers
`winand_devtools.art_first_frame`. This waits for `app.frame.rendered` in the
live DAP session capture, then disconnects and verifies the owned process exits.
When ANGLE is configured, `winand_devtools.art_hwui_resize` launches Breezy with
the GPU renderer, verifies its first direct HWUI frame has `readbacks=0`, resizes
the HWND in steps, and checks intermediate presentation and the final client
size. It sends WM_SIZING and WM_EXITSIZEMOVE and checks the final rectangle
again after another HWUI frame to catch snap-back after mouse release. It
reports launch-to-first-HWUI-frame time. Set `WINAND_PROFILE_STARTUP=1` when
running this CTest to also print the ART phase timings captured in the same run.
The `winand_devtools.art_jit_execution` gate enables ART JIT at first use,
waits for a frame, posts a Breezy click, confirms Android dispatches it, and
requires an app-loader execution marker.
The ART source patch emits that marker after the interpreter-to-compiled
bridge returns, covering managed-to-managed JIT dispatch. The pinned ART
binary has been rebuilt from the current patch and its metadata hash matches
`art-winand.patch`. The latest JIT run reports compiled app methods and reaches
the JIT execution marker, but crashes in `libart.so` during Activity
construction before its first frame. The recorded access violation is in
`FindMethodToCall` after interpreter opcode dispatch; this does not establish
that JIT startup or frame rendering is correct. On a timeout, the test writes
the captured WinAnd diagnostics and process output to a
`winand-dap-session-*.json` file in the system temporary directory. Set
`WINAND_ART_VERBOSE_JIT=1` to request ART's `-verbose:jit` diagnostics during
this test.
The `winand_devtools.art_aot_first_frame` test normally creates and removes an
isolated data/cache root while checking first-launch generation and a cache-hit
launch. Set `WINAND_ART_TEST_ROOT` to retain that root between runs; after the
first run generates its cache, set `WINAND_ART_TEST_CACHE_HIT_ONLY=1` to repeat
only the cache-hit launch while diagnosing compiled execution. Set
`WINAND_ART_TEST_DEBUG_ATTACH=1` to attach a second native DAP session only if
the launch times out; the test pauses the running process and includes native
thread stacks in its failure output without changing the runtime's initial
debug/instrumentation mode. Combine it with `WINAND_ART_TEST_TIMEOUT_SECONDS`
to shorten that diagnostic wait. The timeout defaults to 300 seconds and
accepts values from 1 through 300.

Both Breezy interaction tests post hover enter, move and leave messages and
click “Add a new location”. The software test checks a changed frame fingerprint.
With ANGLE, `winand_devtools.art_hwui_interaction` requires a later HWUI swap
for SearchActivity, zero reported readbacks and DirectComposition presentation
at both resized client sizes. The swap serial identifies a new frame without
sampling its pixels.

CTest sets `WINAND_ART_TEST_POST_CLICK=1` for desktops without foreground
rights. To include Windows hit testing, run the DAP test executable with the
adapter and Breezy executable paths followed by `--breezy-hwui-interaction`,
with that variable unset. This moves the cursor and clicks via SendInput.

Send winand/jdwpVersion with arguments.port to query an existing JDWP
endpoint on 127.0.0.1. The response contains the VM description, JDWP major
and minor versions, VM version, and VM name.

Send winand/attachJava with arguments.port to keep a local JDWP session
open. Then send winand/suspendJava or winand/resumeJava to control the
attached VM. These requests can coexist with a native launch in the same
adapter process. Coordinated stops and mixed stack frames remain pending.

Mixed debug launches automatically use a debugger-owned ephemeral IPv4
loopback listener. No javaPort launch argument is needed. ART receives the
private endpoint through WINAND_ART_JDWP_CONNECT and starts the socket agent
with server=n, suspend=y. The adapter verifies that the connecting Windows
process belongs to its launch. The packaged Android app does not host a JDWP
listener. Actual ART support depends on the staged agent and guest socket
implementation; use the opt-in ART test to verify it on Windows.
JDWP requests have a 5 second reply budget. Transport errors identify the
command set and command number. A timeout on command `1:7` means the socket
handshake completed and the VM did not return its ID sizes.
The adapter ignores unsolicited Android DDMS telemetry while processing JDWP
replies and Java events. Unexpected packet errors include the packet fields.
WinAnd creates guest sockets with overlapped-capable Windows handles so the
agent can send replies while its reader thread waits for another packet.

To inspect decompiled frames in VS Code, run **WinAnd: Build JADX Debug
Source Index** on the APK or DEX being debugged. Set `javaDecompiledIndex`
in the WinAnd launch configuration to the resulting `winand-jadx-index.tsv`.
When original Java source is unavailable, matching frames can open the
reconstructed source as a read-only Java document.

Use standard DAP threads, stackTrace, scopes, variables, setBreakpoints,
stepIn, next, stepOut, continue and exceptionInfo for Java debugging. Legacy
winand/javaThreads and winand/javaStack requests remain available for raw JDWP
IDs. Cross-JNI stepping and interleaved native/Java stacks remain separate
integration work; they are not implied by reverse attachment.
Java `exceptionInfo` includes the throwable's message and up to seven nested
causes when ART exposes those fields through JDWP. The normal Java stack trace
remains available through `stackTrace`.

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
