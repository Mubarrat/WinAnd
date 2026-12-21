# API scope and completeness contract

The intended target is the complete documented **user-mode Windows SDK API
surface** for a selected SDK version, including classic Win32 and the user-mode
component APIs documented alongside it: COM, Shell, networking, security,
graphics, multimedia, diagnostics, devices, and optional SDK components.

"Every possible Win32 API" is not a stable finite set without a baseline.
Windows SDK versions add and retire declarations; APIs are gated by target
version, architecture, feature packages, and optional components. Microsoft's
Windows API reference spans many technology families and includes
legacy/deprecated material. Undocumented `ntdll` exports and kernel-mode DDIs
are not part of the documented Win32 contract and must be tracked separately.

The authoritative coverage baseline is the **latest installed Windows SDK
selected at generation time**. A release must record its exact SDK version and
produce a declaration-level manifest containing, at minimum:

- header and API name;
- native prototype and calling convention;
- import DLL/import library;
- minimum supported Windows version and architecture availability;
- facade owner and instance/static placement;
- x86 stack-byte count;
- generated declaration path;
- ABI verification status.

A release is not "complete" until every eligible declaration in the selected
baseline is either generated or explicitly excluded with a documented reason,
and the diff against the previous baseline is empty of unexplained omissions.

## Current package status

This archive is a corrected, expanded **manual seed**, not a completed
projection. It includes representative APIs from User32, Kernel32, GDI,
Advapi32, Shell32, Shlwapi, OLE32, Comctl32, DWM, and Winsock. It does not yet
contain the SDK-wide declaration generator or the complete declaration-level
manifest. The SDK header inventory script is only the first audit input.

An isolated `clang-cl` code-generation probe verifies the intended member-call
first-argument convention on x86, x64, and ARM64. On x86 it emits the expected
stdcall decorated import and pushes the facade `this` pointer as the native
first argument; x64 and ARM64 use their platform register calling conventions
and undecorated import name. This does **not** validate every declaration,
stack-byte count, runtime behavior, or the C++ object-lifetime model. A native
handle is not a live C++ object, so calling a member through a reinterpreted
facade pointer remains an ABI technique outside ordinary C++ object lifetime.

Do not infer completeness from the number of files or functions in this seed.
