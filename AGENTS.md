# WinAnd runtime investigation

Use the headless [Developer Tools adapter](devtools/README.md) for runtime
diagnostics. Build the relevant components and launch the target through DAP.
Read the session events and locate the first recorded failure, its thread,
and preceding events. Export the capture when comparing runs.

Investigate the responsible implementation, rebuild, and rerun the same
scenario through the adapter. Report the observed before-and-after events and
test results. Add reusable instrumentation to the runtime's structured event
stream as needed. Keep launch diagnostics independent of the GUI and use
the debugging backends for interactive debugging.

For ART debugging, pass javaPort on the DAP launch request and query
winand/jdwpVersion on that loopback port. Record the VM's reply as evidence
of debugger connectivity. Export the startup capture when the endpoint fails
and inspect debug-library import errors before investigating the transport.
Use an adapter-owned launch for tests that stop the target.
