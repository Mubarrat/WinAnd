# Uploaded source review

The starting point was the user's uploaded `src.zip` (28 archive entries).
The rebuild preserves the public-header organization and the `WIN32_SYM`,
`DECLARE_METHOD`, `DECLARE_STATIC_METHOD`, and `DECLARE_HANDLE_WRAPPER`
conventions while correcting several structural inconsistencies.

Changes made in this seed:

- changed the CMake target to a header-only `INTERFACE` library;
- restored the original `com.h` object framework without Windows SDK header
dependencies, backed by SDK-independent COM ABI declarations in `com/abi.h`;
- added an ABI-neutral object core in `com/core.h` for private COM-style
  interfaces such as subsystem-local `cw32::nt` contracts;
- consolidated the duplicate `Bitmap` facade declaration;
- moved GDI operations with HDC as native first argument onto `DeviceContext`;
- moved HWND-first operations onto `Wnd`, including `GetParent`;
- placed APIs without an HWND first parameter but closely related to windows
  as `Wnd` static methods;
- separated Shlwapi path APIs from Shell32 imports;
- added a public-header boundary check and an SDK-header inventory script;
- documented the pseudohandle object-lifetime and ABI caveats.

This review did not validate every native prototype, import library, x86 byte
count, structure layout, or supported-OS annotation. The current headers are
not a verified generated projection.
