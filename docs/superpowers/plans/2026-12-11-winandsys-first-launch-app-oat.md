# WinAndSys first-launch app OAT plan

**Status:** Partially implemented. First-launch generation, cache publication
and reuse, ODEX translation, ART ODEX loading, and the Breezy first-frame gate
are implemented in WinAndSys. ART remains in `-Xint`, so compiled app-method
execution and boot-image translation are still blocked. Unchecked items below
remain outstanding; the `winand` CLI does not bundle a miniature runtime.

**Design:** `docs/design/1-AOT-Translation.md`, “First-launch app OAT
generation”. The Android-target `dex2oat64` from the pinned Android 17 image
will run through a WinAnd guest executable runner. Do not invoke the Linux host
tool, WSL, or a virtual machine.

## Review focus

- `dex2oat64` uses Android Bionic startup and staged ART dependencies; an ELF
  shared-object loader is not sufficient to start it as a process.
- APK base/split identity, boot image, runtime, compiler, options, and
  translator versions must all invalidate cache entries when they change.
- ODEX/VDEX and their TLS/syscall plans must be published as one verified
  generation; a partially written generation must never reach ART.
- ART must execute app OAT without enabling unverified JIT-generated code.
- Failure to execute or translate an unsupported binary must leave the
  interpreter baseline usable and report the failure in diagnostics.

## Task 1: Start an Android target ELF as an isolated WinAnd guest process

**Files:**
- Modify: `winandsys/winand_runtime/include/elf_image.h`
- Modify: `winandsys/winand_runtime/src/elf_image.cpp`
- Modify: `winandsys/winand_runtime/src/runtime.cpp`
- Modify: `winandsys/winand_runtime/CMakeLists.txt`
- Test: `winandsys/winand_runtime/tests/elf_tests.cpp` and a new x86-64 PIE
  executable fixture

**Interface:** Add a WinAndSys-owned execution entry point that accepts a
validated Android ELF path, bounded argument/environment records, a staged
system root, and a timeout. It returns the guest exit status and bounded
diagnostics. It does not create an Android VM or display a window.

- [x] Add a PIE fixture that reads argv, initializes Bionic TLS, uses a decoded
  syscall, and exits with a known status; first demonstrate the runner test
  fails because the current loader accepts only shared-object loading.
- [x] Inspect the staged `dex2oat64` ELF header, interpreter, dynamic imports,
  TLS segment, and initialization requirements against the matching AOSP
  source before choosing process startup and stack construction.
- [x] Implement isolated guest-process startup and cleanup, including a
  bounded startup stack, Bionic startup, TLS binding, syscall registration,
  timeout, cancellation, and full handle/mapping cleanup.
- [x] Prepare the staged `dex2oat64` itself with the existing packed TLS and
  syscall planner; verify the exact source and prepared hashes at execution.
- [x] Run the focused ELF tests and the full Windows Debug CTest suite.

## Task 2: Add a versioned configurable AppData OAT cache

**Files:**
- Modify: `winandsys/winand_runtime/src/app_config.h`
- Modify: `winandsys/winand_runtime/src/app_config.cpp`
- Modify: `winandsys/winand_runtime/tests/app_config_tests.cpp`
- Create: `winandsys/winand_runtime/src/app_oat_cache.h`
- Create: `winandsys/winand_runtime/src/app_oat_cache.cpp`
- Create: `winandsys/winand_runtime/tests/app_oat_cache_tests.cpp`
- Modify: `winandsys/winand_runtime/CMakeLists.txt`

**Interface:** Parse an independent AOT setting (`interpreted` or `aot`) and
optional cache directory. Default to `interpreted` and
`%LOCALAPPDATA%\WinAnd\data\dalvik-cache`; reject malformed, relative when a
fully qualified path is required, or unwritable overrides. Cache entries are
keyed by base/split APK SHA-256, system/boot-image identity, `dex2oat64` hash,
compiler options, and translator/manifest versions.

- [x] Add runtime app-config parsing tests for interpreter/AOT mode, the
  AppData-root default cache path, configured absolute paths, and malformed
  or relative settings. The ART launch path consumes this setting.
- [x] Add cache tests for cache-key changes across APK splits, system, boot
  image, runtime, compiler, compiler options, and translator version; malformed
  and truncated manifests; stale inputs; artifact corruption; missing required
  outputs; successful publication and cache reuse.
- [x] Implement a fixed-version bounded manifest with hashes for ODEX, VDEX,
  TLS plan, optional syscall image/plan, APK inputs, runtime/compiler identity,
  and compiler options.
- [x] Publish complete generations in a same-volume temporary directory and
  atomically rename only after every artifact and hash validates. Serialize
  same-key publishers with a Windows lock and never trust cache paths from the
  manifest.
- [x] Test duplicate artifact records, cleanup of interrupted temporary
  generations, and concurrent same-key publishers.

## Task 3: Generate and prepare app OAT through WinAndSys

**Files:**
- Modify: `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify: `winandsys/winand_runtime/src/art_guest_paths.h`
- Modify: `winandsys/winand_runtime/tools/prepare_aot.cpp`
- Modify: `winandsys/winand_runtime/CMakeLists.txt`
- Modify: `winandsys/CMakeLists.txt`
- Test: `winandsys/winand_runtime/tests/art_guest_paths_tests.cpp`,
  `winandsys/winand_runtime/tests/preparation_tests.cpp`, and new app-OAT
  integration fixtures

**Interface:** Before creating the app Java VM in AOT mode, WinAndSys checks
the cache, invokes the matching staged Android `dex2oat64` when absent, runs
the existing `aot-plan` against the generated ODEX, validates all outputs,
then publishes and maps the selected ODEX through `ResolveGuestOatPath`.
Generated plans bind to the exact generated ODEX; the cache manifest binds
that ODEX to every source APK and the selected system/compiler inputs.

- [x] Exercise a cache miss and hit through the Breezy DAP integration gate;
  cache unit tests cover invalidation when APK and staged runtime identities
  change. A small synthetic DEX fixture remains future work.
- [x] Pass every code-bearing base/split APK as paired dex file/location inputs,
  construct the ordered `PCL[...]` class-loader context, and omit resource-only
  APKs. Unit tests cover ZIP DEX detection, malformed archives, ordering, and
  context/input agreement. A real code-bearing split APK integration remains
  to be added.
- [x] Pass the staged boot class path, boot image, ISA, compiler filter, and
  output paths to `dex2oat64`; reject unsupported package layouts and output
  combinations explicitly.
- [x] Ensure the native preparation executable and decoder needed for ODEX
  TLS/syscall plans are staged with WinAndSys, not bundled into the CLI.
- [x] Prepare syscall image/plan and TLS plan from generated ODEX bytes; reject
  unsupported instructions and never mark partial output prepared.
- [x] Add diagnostics for cache hit/miss, compiler timing/status, plan
  validation, and the selected OAT path.
- [x] Run focused preparation, ELF, path, and cache tests; then full CTest.

## Task 4: Execute prepared OAT without enabling JIT

**Files:**
- Modify: `winandsys/winand_runtime/src/art_vm_startup.cpp`
- Modify: `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify: `winandsys/winand_runtime/tests/art_vm_session_tests.cpp`
- Modify: `devtools/tests/dap_session_tests.cpp`
- Modify: relevant AOT and support documentation

- [x] Preserve `-Xint` in both modes until the Android boot image is translated;
  the AOT integration gate verifies ART loads the matching ODEX through the
  guest linker before the first Activity frame.
- [ ] Translate and verify the Android boot image and generated code, then add a
  DevTools gate proving compiled app methods execute while preserving Breezy's
  first-frame and location-search behavior. The current gate proves ODEX load,
  not compiled-method execution.
- [ ] Add failure tests for missing/stale OAT, compiler timeout/failure,
  unsupported translation, and cache corruption; preserve the explicit
  interpreter fallback behavior.
- [ ] Run `cmake --build --preset build-ninja-clang-debug`, focused CTest,
  full `ctest --test-dir build/winand -C Debug --output-on-failure`, and both
  Breezy gates in interpreted and AOT modes.
- [x] Update `README.md`, `winand/SUPPORT.md`, `docs/ROADMAP.md`, and
  `docs/design/1-AOT-Translation.md` to state exact implemented and remaining
  capability boundaries.
