# WinAnd Developer Tools

The protocol adapter is the active DevTools build. Start it as a child
process from a DAP client or test harness, with stdin and stdout connected
to pipes. It uses the packaged EXE's normal launch path and consumes its
stdout and stderr. Tests do not need to set ART probe flags.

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
Use extension version 0.0.2 or newer so VS Code activates the adapter
when it resolves a WinAnd launch. Select **WinAnd: Launch diagnostics**
in Run and Debug and press F5. Pick the packaged WinAnd EXE. The Debug Console shows the
live launch output, including the structured startup diagnostics. To pin a
specific package, set the launch configuration's program to its path.

Set winand.adapterPath in VS Code settings if you use a different build
directory. Relative paths are evaluated from the workspace root.
This configuration uses DAP diagnostic launch mode.

## Headless protocol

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
Use winand/readLiveOutput to reread buffered output by byte offset. Disconnect
releases capture handles and does not terminate the executable.

Send **winand/readSessionEvents** to read structured events from the current
launch while it runs or after it terminates. Pass the returned `nextOffset`
as `arguments.offset` to read subsequent pages, up to 200 events per response.
Each record carries a sequence, UTC timestamp, Windows process and thread IDs,
stage, and severity. ELF import failures also identify the requesting module
and unresolved symbol. The response includes the session ID, event count,
capture truncation flag, and exit code when available.

The winand_devtools.dap_session test runs a child executable through the
adapter and verifies framing, streamed output, and exit status. The same
test runner accepts a packaged executable as its second argument and an
expected event name as its optional third argument. Before creating the VM,
the runtime checks the framework dependency graph and reports unresolved
symbols with their requesting modules under the framework.imports stage.

Send winand/jdwpVersion with arguments.port to query an existing JDWP
endpoint on 127.0.0.1. The response contains the VM description, JDWP major
and minor versions, VM version, and VM name.

ART hosting a JDWP endpoint, breakpoints, stepping, and the loopback HTTP API
are pending.

## GUI Notice

(GUI for devtools is postponed, we couldn't come to any final decision about what to use to make GUI)
