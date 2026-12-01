# Packaged host symbols

`winand_stub.exe` is a release-style host in every build configuration. It
uses release optimization flags and the release dynamic CRT; a separate
`winand_common_stub` target prevents Debug STL/CRT objects from being linked
into it. The CLI, runtime, DevTools and test fixtures still use their original
build configuration. Both host configurations disable identical COMDAT
folding for reliable source identity.

When `WINAND_BUILD_DEVTOOLS=ON`, the host's full linker PDB is written to
`build/winand/devtools/symbols/<configuration>/winand_stub.pdb` (relative to the
configured build root). Only intermediate objects and this private PDB contain
full debug data. Keep the small RSDS debug-directory record: LLDB 21.1.8 uses
its GUID and path to find the matching PDB. `app build` and `app update` copy
only the executable and package content, not the PDB. Do not distribute the
DevTools symbol store with applications. When DevTools is disabled, the host
links without a PDB or CodeView record.

A Debug runtime can be launched by the same optimized host. Stepping through
optimized host code can skip lines, and variables may be optimized out. This
policy provides equivalent host build settings, not byte-for-byte identical
executables across independently linked builds (timestamps, paths and symbol
identities can differ). Repackage using the freshly built CLI after changing
the host. A PDB from an earlier build must never be forced onto a different
host. Keep matching symbols for each build that you need to debug. A moved
build may need the matching symbol file at its recorded location.

The `winand_stub.private_symbols` test verifies the host/PDB identity, release
CRT imports, and identity preservation across both packaging operations.
