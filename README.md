# WinAnd

WinAnd packages Android apps as Windows executables and provides a Windows-native compatibility runtime for Android x86-64 code.

## Very First Screenshot

![Very First Screenshot](docs/images/screenshots/Screenshot%202026-12-09%20082006.png)

## Why WinAnd

Microsoft removed Windows Subsystem for Android (WSA) and the Amazon Appstore
from the Microsoft Store on March 5, 2025. WinAnd is building an independent,
open-source way to bring Android apps to the Windows desktop.
[Microsoft Support](https://support.microsoft.com/en-us/windows/apps/mobileapps/install-mobile-apps-and-the-amazon-appstore-on-windows)

WinAnd packages an APK as an EXE that can open from Explorer or the Start menu
and run in a Windows window. WinAndSys runs Android x86-64 guest code in the
Windows process without a separate Android virtual machine. Earlier Breezy Weather runs reached Activity resume and passed the
software first-frame and search-click gates. The current packaged check
did not reach the first Android frame. Broad app compatibility and the full
Android window, graphics, and input pipelines remain in development.

- **Run Android code in a Windows process.** WinAndSys maps x86-64 Android ELF
  libraries from a staged AOSP build and supplies Windows-backed Bionic
  interfaces, guest thread-local storage, and Linux syscall handling. This
  design runs guest code in-process and uses stock AOSP binaries as inputs,
  with targeted translation where the Android and Windows ABIs differ.
- **Package once and select a shared runtime.** An EXE preserves its original
  APKs and can carry the app's icon and version metadata. Build an EXE for
  distribution, install it for Windows shell integration, or run an APK
  directly for development. A packaged EXE uses a compatible WinAndSys
  installation, which can serve multiple apps.
- **See where startup fails.** The headless Developer Tools adapter follows the
  normal launch path and exposes startup stages, thread context, and failures
  to diagnostic clients. It supports the Debug Adapter Protocol for VS Code
  and native debugging, with opt-in ART JDWP for Java debugging.
  [Developer Tools setup](devtools/README.md)
- **Build on open-source components.** Original WinAnd code is MIT-licensed.
  The runtime uses staged, non-GMS x86-64 AOSP artifacts. Third-party components
  retain their own licenses. [License and third-party notices](LICENSE.md)

### Built for future Android releases

Our goal is to make Android version upgrades straightforward. Once WinAnd's Android 17 implementation is complete, subsequent Android releases should require substantially less architectural work.

Unlike approaches that maintain modified AOSP forks or independently reimplement parts of Android, WinAnd is designed to work with upstream Android. We build the compatibility architecture around Android rather than creating a permanently divergent Android distribution.

When Android 18 arrives, we aim to be among the first compatibility platforms to support it: adopt the new AOSP system image, adapt to changes in Bionic, ART, and the Android framework, and validate application compatibility.

### Genuine Google Mobile Services support

We also aim to support user-provided Google Mobile Services (GMS), including Google Play Store, without requiring third-party reimplementations such as microG.

Our goal is to achieve this through legitimate, user-provided components and supported integration methods, respecting Google's licensing, distribution, and service terms. WinAnd will not bundle or redistribute proprietary Google components without authorization.

**Build the compatibility architecture once. Evolve it with Android.**

## Project status

**Current status:** WinAnd keeps the native window hidden until its
first frame is presented and committed. Software and DirectComposition
fixtures verify the reveal; a packaged Breezy Weather first-frame run
still timed out. An earlier source-only Windows Debug CTest run passes 58/60: `winand.service_lifecycle`
fails because its broker control section cannot be created, and
`winandsys.binder_services` fails its Android 17 `WindowSession.relayout`
reply-layout assertion. Input still uses the detached software fallback, and
the normal Android `InputChannel` and `WindowManager`/Surface pipeline remain
incomplete. The source-only build does not stage Android artifacts and cannot
launch an app. It also omits the AOSP-dependent `aot_worker_smoke` integration
test because there is no staged system tree in this configuration.

| Area | Current result |
| --- | --- |
| Windows launcher | Inspects and packages Android inputs, selects a WinAndSys runtime, and opens the Win32 host. Direct APK launch and packaged EXE launch use separate preparation paths. |
| ART and app launch | ART creates the VM. First-launch app ODEX/VDEX preparation is runtime-owned and can produce a cache, but compiled ODEX installation/execution is not currently verified with stock ART. ART JIT is rejected at startup until WUGE provides ART entry dispatch, metadata integration, invalidation, and reclamation. Boot-image code execution is also unverified. |
| Unified guest execution (WUGE) | Mapping identities, dynamic publication, immutable RX shadows, and translation for tested instruction subsets are implemented. Dynamic near CALL/RET use generation-aware dispatch. Indirect JMP can resolve a verified same-generation entry or transfer its active lease to a verified published target generation, preserving the current guest return frame. The Windows `winand_runtime.guest_process_start` gate passes (1/1) for the static ELF process-entry fixture, and `winand_runtime.art_vm_session` passes (1/1) for ART VM lifecycle/native callback dispatch. Static ELF initializers and arbitrary guest entrypoints still do not use one universal dispatcher. No ART publication adapter is active; ART JIT compiled-method execution, runtime metadata integration, complete alias write tracking, and safe reclamation are not implemented. AOT plan integration for control-flow gates remains incomplete. |
| Rendering and input | The native host uses cw32 window/message dispatch and its window, input-state, shell/icon, version, multimedia, and COM facades; specialized monitor, pointer-info, mouse-leave, IME, and graphics APIs remain SDK boundaries. Win32 mouse, wheel, keyboard, character, and IME input conversion is implemented. The software Breezy interaction gate passes through the detached DecorView fallback and advances Choreographer. GPU mode renders Breezy HWUI through ANGLE/D3D11 directly into the DirectComposition swap-chain buffer; the resize gate passes with `readbacks=0`, while the latest GPU interaction gate fails before confirming Android input dispatch, location-search launch, and the next frame. Software mode remains supported. Normal attached ViewRootImpl input and the Android SurfaceControl/BLAST/BufferQueue path are still incomplete. |
| Binder and services | The out-of-process broker implements a tested subset of Android 17 Binder transport and framework services. It also has a tested bounded desktop Section/Event channel and in-memory task/window state, but framework launch/window transactions do not yet use that state. The Binder driver, service coverage, FD/reference semantics, and WindowManager integration remain partial. |
| GPU and JIT | ANGLE chromium_7258#3 can be staged beside the runtime. GPU mode initializes HWUI on ANGLE/D3D11 and presents directly to the host swap chain without CPU pixel readback; Breezy resize passes, while the latest GPU interaction gate fails. This uses a host-backed EGL client-buffer surface, not a complete Android native-window/BufferQueue implementation. Stock ART JIT publication, GS translation, ART metadata integration, and safe invalidation remain incomplete. |

See [ART startup diagnostics](winand/SUPPORT.md#art-startup-diagnostics), the
[Binder design](docs/design/2-nt-namespace-binder.md),
[interactive rendering design](docs/design/3-interactive-rendering-and-gpu-presentation.md), and the
[roadmap](docs/ROADMAP.md) for evidence and remaining work.

Per-app runtime loading can tune framework ELF mapping with
`runtime.loading.elf_workers` (integer 1–32). The default limit is 16 and is
clamped to the machine's available hardware threads. This controls parallel
mapping within dependency waves; Android library initialization still follows
dependency order. `runtime.loading.gc_threads` independently sets ART's
parallel GC worker count (integer 1–32); when omitted, ART chooses its default
from the host processor count. Breezy profiling showed variable results for
eight versus host-sized GC worker counts, so WinAnd leaves the default
unchanged. Apps can set the per-app value to tune the tradeoff.

ANGLE is optional and is not fetched by normal CMake configure. Its x64 vcpkg
manifest and exact revision are in [winandsys/angle](winandsys/angle/README.md).
After installing that manifest, set `WINAND_ANGLE_PACKAGE_ROOT` to its
installed root to stage ANGLE DLLs and the license notice. GPU rendering is
the default whenever the build includes ANGLE: apps without a
`graphics.renderer` setting (or with `"gpu"`) use the HWUI path, falling back
to software rendering if ANGLE initialization or rendering fails. Set
`graphics.renderer: "software"` in the app config to force the software
renderer. `WINAND_HWUI_EGL_DIAGNOSTICS=1` enables bounded EGL diagnostics.

The Windows CMake build downloads the x86-64 AOSP Cuttlefish image from
`aosp-android-latest-release` and stages it under
`build/winand/winandsys/bin/android`; a local `system.img` can override the
download. Raw extraction and verified prepared plans use a persistent cache
under `%LOCALAPPDATA%/WinAnd/aosp-cache` by default, shared across Debug and
Release and preserved by CMake clean (`WINAND_AOSP_CACHE_DIR` changes it).
The native C++ preparer writes packed binary syscall, FS/GS TLS, and
BoringCrypto plans. There is no JSON plan fallback. Fused
`mov eax, imm32; syscall` sites use direct-call bridges; standalone syscall
sites keep the `ud2` VEH path. Guest `%fs` accesses use prepared thunks backed
by per-thread guest state through the documented Windows TLS API; Windows FS
is never rebound for guest TLS. `%gs` guest accesses use prepared thunks while
Windows GS remains the TEB base. Packed TLS plans use WATLS005 and bind the
API helper at load time.
AOSP staging validates the pinned image and preparation generation, then
captures a canonical WFB1 v11 `framework-bundle.bin` with the build's
`winand_aot_worker`. The generated cache lives at
`build/winand/winandsys/bin/android/framework-bundle.bin`; CMake copies it into
the staged system tree for runtime and app preparation. The generated bundle
is not stored in or fetched from the source tree. Launch memory-maps and
restores its prepared images with recorded process-local fixups. A source
mismatch fails framework restoration.
AOSP libc/libm are provided by `libbionic-win.dll`
and are not loaded as guest ELF files. See the
[native translation design](docs/design/1-AOT-Translation.md) for limits and
integrity details.

### ART and WUGE

After constructing the framework images from the bundle, startup maps the staged x86-64
`boot.art`, `boot.oat`, `boot.vdex`, and their available split artifacts
read-only and asks Windows to prefetch them before ART creates the VM.
ART still performs image admission and process initialization.

WinAnd uses the pinned, unmodified ART runtime from the Android system image.
Both ART source patch files and the ART build scripts have been removed; WSL is
not required to build WinAnd. The deprecated `WINAND_PATCHED_ART_DIR` CMake
cache variable is rejected. An optional `WINAND_UNPATCHED_ART_DIR` can supply a
separately built ART artifact set; CMake validates its pinned source revision,
checksums, notices, and x86-64 ELF identity.

WUGE currently tracks selected executable mapping identities and code-range
generations. Guest mappings created through Bionic `mmap`/`mprotect` retain
guest execute permission as metadata but are host non-executable; publication
snapshots source bytes and emits an RX shadow, and the lease helper can resolve
tested entries into that shadow. Translation supports selected instruction
forms, including shared dynamic/AOT guest-state thunks for the four x86-64
FS/GS base instructions, and rejects unsupported instructions. Bionic VFS
file writes and truncations invalidate published code for matching mapped
objects before mutation, close admission for stale generations, and prevent a
dormant lease from entering retired shadow code. Existing executions may
finish on their immutable shadow.
Shared disk/memfd aliases use file identity, and shared ashmem aliases use a
per-object WinAnd identity. Host writes outside WinAnd and other mutation
paths remain unobserved. Registered static ELF callbacks now enter translated
shadows through the scoped generation-lease path. Registered function symbols
can be prepared lazily through that same translator when an entry lease is
requested. Static ELF process entry and initializers still bypass generation
dispatch. An indirect JMP can transfer its active lease to a verified target
generation while preserving the existing guest return frame. The current Windows
build compiled these paths, and focused ELF execution, Bionic, decoder, and
translator tests pass. Complete alias write tracking, runtime metadata
integration, and safe reclamation are also incomplete.
The lease API also provides a nested call scope that pins a resolved shadow
through an ordinary return. Dynamic CALL/RET gates now record guest return
PCs, validate them in the retained caller generation, map returns to the caller
shadow, and release the callee lease afterward. Focused Windows tests cover
this dispatch, including GS-based indirect calls and invalidation while a
nested call is active. Published-code regressions execute indirect JMPs both
within one generation and across generations, with the cross-generation case
preserving the root guest return. AOT plan integration, Android exception
unwinding, and universal entry routing remain unsupported. Abandoned scopes are released at
Bionic thread exit after guest destructors and pthread-key callbacks run.
The full Windows build remains blocked during AOSP preparation: the WATLS
planner encounters `callq *%gs:0x1d8` in `libart.so:0x22c9e1`, but that
prepared-plan path does not yet route CALL/RET through the common dispatcher.
The experimental ART `CommitCode` detour has been removed because it did not
register shadow code with ART or satisfy ART's metadata and execution-lifetime
contracts. A configured ART JIT request now fails explicitly until those WUGE
requirements are implemented; no ART JIT execution capability is claimed.

**WUGE-005 bundle binding check (2026-12-31):** WFB1 capture and restore
reject process fixups outside writable data, including slots sharing a
page with declared guest code. The full Windows clang-cl/Ninja build
with AOSP staging passed, and the rebuilt worker validated the staged
framework bundle. Focused CTest: 3 passed, 0 failed (bundle round-trip,
capture cache, and AOT worker smoke). Static ELF source mappings can
still be executable; this does not complete WUGE-005.

**Full Windows CTest before and after the ELF CFI change (2026-12-31):
77 passed, 13 failed or timed out in each 90-test run.** All seven configured Breezy Weather DevTools ART gates
failed or timed out. The JIT-at-first-use and AOT first-frame configurations
both encountered the pre-VM ART JIT admission guard. The plain first-frame
test timed out at 180 seconds. No JIT-enabled target reached a first frame,
so the JIT sizing stress run could not be verified.

**WUGE-009 ELF CFI check (2026-12-31):** Bionic now dispatches ELF
`__cfi_check` through a generation lease and aborts on failed admission.
The Windows regression executes the check from a shadow with read-only
guest source and verifies call-depth cleanup. Full clang-cl/Ninja with
AOSP staging passed; focused CTest: 4 passed, 0 failed (native import/CFI,
translator, bundle round-trip, and AOT worker smoke). ART quick entrypoints
and other unaudited entry paths remain open.

**Pre-boot launcher reuse (2026-12-31):** With a staged Windows
clang-cl/Ninja build, the packaged Breezy Weather relaunch reused the
existing broker task and exited with code 0 in about 0.30 seconds. The
second process did not open the guest bundles or create a window. The
existing window was visible under the earlier reveal policy (1008 x 729 client area); foreground activation
was attempted but did not change the foreground window in this run.
Focused CTest: 4 passed, 0 failed. This path does not deliver a Binder
Intent and did not add WUGE invariant coverage. All 15 conformance
estimates are unchanged; their arithmetic mean is **47.50%**.

**First-frame window reveal (2026-12-31):** The Win32 host stays hidden
during startup and is shown only after successful frame presentation and
DirectComposition commit. It then requests foreground activation. The
Windows clang-cl/Ninja build with AOSP staging passed. Focused CTest:
6 passed, 0 failed, including software and DirectComposition regressions
that check the first committed frame reveals the host with non-zero
client bounds. No WUGE estimate changed.

**WUGE Windows regression run (2027-01-02):** The Windows clang-cl build
and eight focused CTest gates passed: ELF execution, stripped code ranges,
process entry, guest translator, native import dispatch, native preparation,
framework bundle round-trip, and Bionic JIT identity. These results do not
verify packaged ART execution or change the WUGE conformance estimates.

**WUGE syscall gateway (2027-01-02):** The Windows clang-cl build and
the full Bionic CTest gate passed (1/1). The libc wrapper and raw x86-64
syscall now share process-private expedited `membarrier` support. Query
reports only supported commands; an unregistered call, invalid flags,
and the unsupported sync-core variant fail with guest errno. This
does not establish ART startup or change the WUGE conformance estimates.

**Static source range validation (2027-01-02):** The Windows clang-cl build
and focused CTest gates passed for ELF execution, stripped ELF code ranges,
and the guest translator (3/3). Static cache hits validate the registered
source extent; misses use the common decoder without trimming undecodable
trailing bytes. The new fixture rejects a valid RET followed by a truncated
instruction. Making the existing callback fixture's source non-executable
caused a Windows access violation in CTest and remains unresolved. This
does not close WUGE-005 or change the conformance estimates.

## Build and test on Windows

Open an x64 Visual Studio developer prompt with the Windows SDK, clang-cl, Ninja, and CMake 3.24 or newer available.

The previous `WINAND_PATCHED_ART_DIR` cache variable is deprecated and rejected.
To compile WinAnd without staging AOSP artifacts, reconfigure the existing
build directory with staging disabled and both current ART override paths empty:

```powershell
cmake -S . -B build/winand `
  -DWINAND_FETCH_AOSP_PREBUILTS=OFF `
  -DWINAND_PATCHED_ART_DIR="" `
  -DWINAND_UNPATCHED_ART_DIR=""
cmake --build build/winand --parallel
```

Run the configure command before building so CMake clears any old cache values.
For an Android runtime build, keep AOSP staging enabled. An optional
`WINAND_UNPATCHED_ART_DIR` can select a separately built stock ART artifact.

This is a source-only build: it compiles WinAnd but does not stage the Android
system image, framework libraries, or ART artifacts, so it cannot launch an
Android app. Do not edit generated metadata or disable provenance validation
to work around a mismatch.

```powershell
cmake --preset ninja-clang-cl-debug
cmake --build --preset build-ninja-clang-debug
ctest --test-dir build/winand --output-on-failure
```

The presets share `build/winand`. Reconfigure when switching presets. See the [support and release checks](winand/SUPPORT.md) for AOSP image staging, runtime diagnostics, and verification in a clean Windows VM.

## Using the CLI

Run these examples with the built `winand.exe` on your PATH.

```powershell
winand app inspect example.apk
winand app build example.apk --out-dir .
winand app build base.apk --package split_config.x86_64.apk --out-dir .
winand app run example.apk
winand app install example.apk
winand app list
winand runtime list --json
winand doctor --json
```

- **Build** embeds the input package bytes in an executable based on `winand_stub.exe`. Windows metadata and the icon are derived from the package when the relevant resources are available.
- **Install** builds an executable and registers it with Windows. Installation is per-user by default. Use an elevated prompt and `--system` for a system-wide installation.
- **Run** launches a package directly through WinAndSys. Use `--runtime <name>` or `--winandsys <directory>` to select the runtime explicitly. Arguments after the first literal `--` are forwarded to the app.
- **Runtime default** selects a preferred WinAndSys folder. Use `winand runtime default --clear` to clear the selection while keeping registered folders.
- **Inspect** reads package or executable metadata. Use `--json` for structured output from the CLI.
- **Help and inventory output** use aligned columns in terminals. Inventory
  commands (`app list`, `runtime list`, and `service list`) switch to TSV when
  redirected and retain structured JSON output when requested.
  `winand --help --format json` emits a compact command schema. Conflicting format or
  verbosity selectors and repeated scalar options fail with exit code 2.

The CLI is intended to remain a first-class interface even when a graphical management application becomes available. The future GUI is intended to build on the same underlying command and runtime infrastructure rather than maintain a separate implementation of runtime management.

Guest code uses the Windows permissions of the launching process. Use external isolation if you need a separate trust boundary. See the [security policy](SECURITY.md) for the security model and reporting instructions.

## Packaging and portability

- **Package inputs.** Build and inspect APKs, APK bundles such as APKM, XAPK, and APKS, and Android App Bundles (AAB). You can pass split APKs explicitly with repeatable `--package` options. The packager can preserve a bundle as supplied. Generating device-specific APKs from an AAB and successfully launching every bundle layout are separate capabilities.
- **Application metadata.** The C++ reader examines Android manifests and resource tables for package identity, labels, versions, and launcher icons. When present, Android's `roundIcon` is preferred for the Windows app/window icon; otherwise the regular launcher icon is used. The host window stays hidden until it has presented the first Android Activity frame, with no icon splash screen. Icons are embedded at 256×256 resolution. Some adaptive or vector icon styles still require raster assets in the package or a density split.
- **Single-file payload.** The builder uses `winand_stub.exe` and writes uncompressed ZIP members, including members of nested split APKs, to a versioned `WINANDEX` section in the PE overlay. Build and install check expansion size, entry count, nesting, compression ratio, and overlapping ZIP member data before writing expanded output. The original packages remain in the `WINANDPK` overlay so existing readers can launch them and their bytes and signatures are preserved. A compatible WinAndSys runtime is still required. Current launchers use the original packages. Direct access to the expanded section is future runtime work. When the package contains `lib/x86_64/*.so` libraries, the builder also captures them into a canonical app bundle written as a `WINANDAB` overlay section (disjoint guest arena, TLS IDs continuing the framework sequence); pure Java/Kotlin packages get no app bundle. See the [bundle design](docs/design/5-framework-app-bundles.md).
- **Release CRT packaging.** Release `winand.exe` and `winand_stub.exe` statically link the Microsoft CRT, so each packaged application remains a single EXE without a VC runtime installation. The WinAndSys Release install places `vcruntime140.dll`, `vcruntime140_1.dll`, and `msvcp140.dll` beside its DLLs. Debug CRT DLLs are never installed.
- **Mapped package access.** The launcher can read overlay payloads through a Windows file mapping without unpacking the complete archive at startup. Guest execution may still decompress entries, allocate memory, and write application data. The CLI can also pass packages directly to the runtime through `winand app run` without creating an EXE.
- **Runtime selection.** Register existing WinAndSys folders with `winand runtime add`, inspect them with `runtime list`, and select a preferred folder with `runtime default`. Per-app settings live in `.winand.jsonc` beside the app or in the working directory. Parent configs resolve from the selected file's `parent` chain. `winand app run --config <file>` or a packaged EXE's `--config <file>` selects a valid existing JSONC file instead of automatic discovery. Saving updates only the selected setting in place, preserving existing comments, structure, encoding, and indentation; a new file uses tab indentation. The launcher can also consult the registration store through the CLI or offer a Windows task dialog and folder picker. Distinct EXEs can coexist as files. Independent profiles or concurrent installed versions for one Android package identity are outside the verified workflows.
- **Bionic exposure (honest by default).** WinAnd exposes the real Windows host to Bionic by default: every drive under `/mnt/<drive>`, real `/proc` entries, the real hostname, and full network access. The per-app `bionic` section in `.winand.jsonc` (see [schemas/winand.config.schema.json](schemas/winand.config.schema.json)) selectively hides or overrides pieces of that exposure: `fileMapping` guest-to-host directory overrides, `mountMntDrives: false` to hide `/mnt`, `processVisibility` (`host` default, `guest` for this runtime only, `hidden` to hide `/proc/<pid>`), `uid`/`gid`, `hostname`/`unameRelease` spoofing, `network.allowLoopback`/`allowLan` blocks, `allowFork`/`allowExec` intent flags (no guest backend yet; still `ENOSYS`), and extra guest `environment` variables. Omitting the section keeps the honest defaults. Legacy `fs.mounts` entries are merged into `fileMapping`.
- **Windows registration.** Building or copying an EXE requires no app registration. The optional `app install` command creates normal Windows integration, including Start menu and Installed apps entries and supported file associations. Runtime discovery uses file-based configuration. Installing a package is distinct from registering a WinAndSys folder.

For a trusted package that exceeds the ZIP-bomb thresholds, pass `--no-scan` to `winand app build` or `winand app install`. Both modes check available space on the output drive for the staged EXE, including the original packages and expanded entries. Malformed archives still fail to build.

## Runtime components

| Component | Role |
| --- | --- |
| WinAnd CLI and stub | Package inspection, executable generation, Windows registration, and runtime selection. |
| winand_runtime.dll | Windows launch ABI, embedded APK handoff, and Bionic loading. |
| winand_framework.dll | Android engine session, Win32 windows and menus, DirectComposition presentation, and Windows input. |
| winand_art_bridge.dll | ELF import resolution, interpreted ART startup, and framework JNI registration. |
| libbionic-win.dll | Windows-backed Android libc, libm, and libdl interfaces. |

The [staging guide](winand/SUPPORT.md#aosp-image-staging) covers non-GMS x86-64 images from AOSP CI or local AOSP builds. See also the [design documentation](docs/design/README.md).

Guest Binder-device access lazily starts or attaches to the per-installation
`winandsys.exe` broker. Its tested Binder subset includes ServiceManager
registration and lookup, Android 17 kernel Parcel headers and `Service` typed
return objects, `listServices`, service-notification registration and callback
delivery, `isDeclared`, synchronous transactions between Windows processes,
Binder-object handle translation, and death notifications.
The mmap area and Binder command set are still partial; general file descriptor
transfer, complete reference semantics, Android framework services, and the
normal Activity window lifecycle are not implemented. A software first-frame
path exists, but it bypasses Android's regular WindowManager/Surface pipeline.
See the
[NT namespace and Binder design](docs/design/2-nt-namespace-binder.md) for the
supported protocol and remaining gaps.

## Current runtime work

The current Breezy Weather path creates the app context and launcher Activity,
resumes it, and uploads software-rendered frames into the Win32 window. Win32
mouse, wheel, keyboard, character, and IME events are converted to Android
events. When ViewRootImpl has no receiver, the verified click path dispatches
through the attached DecorView. The DevTools interaction gate clicks “Add a
new location,” observes the SearchActivity launch, and confirms a newly
presented frame containing the search UI. The runtime pumps
the main Looper from the synthetic display-vsync source and requests an
immediate software redraw after input. Completed frames are copied by the host
before presentation, so `Present(1)` does not hold the Android runtime worker.
The software path still uses Bitmap/Canvas and CPU pixel extraction. Same-
process Activity transitions reuse one attached Window because the full
WindowManager/Surface path is unavailable. Android `InputChannel` and gralloc
integration are not implemented.

Remaining work includes completing Android's InputChannel and
WindowManager/Surface integration, including the native
SurfaceControl/BLAST/BufferQueue path. Direct ANGLE/D3D11 presentation through
the host swap-chain buffer is implemented, but it is not Android's native
surface pipeline. WUGE uses unmodified ART, but no ART publication adapter is
active. The generic translator handles selected dynamic-code forms, including
32-bit and 64-bit FS/GS `MOV` loads/stores with base/index/scale addressing; it does
not route ART compiled entries through WUGE, register ART runtime metadata, or
provide ART-safe invalidation and reclamation. ART JIT requests fail explicitly
until those contracts are integrated.
The Bionic mapping layer strips host execute permission from guest source
pages and permits execute transitions only through the configured translator.
The custom static ELF loader and all of its executable mappings are not yet
covered by that non-executable-source boundary. Static entry and initializer
calls now request a leased shadow, and the ELF integration test passes, but
cross-generation indirect control flow remains unsupported. See the
[roadmap](docs/ROADMAP.md) for current status and limitations.


## Repository layout

Developer Tools provides live diagnostics over DAP via stdin/stdout or loopback TCP, native debugging, and opt-in embedded ART JDWP. A packaged Breezy Weather launch returned JDWP 1.8 from Dalvik. The local VS Code extension uses the same adapter. The WinUI workbench sources are archived. [Developer Tools setup and protocol](devtools/README.md).

| Directory | Contents |
| --- | --- |
| `common/` | Shared configuration, encoding, and package code |
| `winand/` | CLI, executable stub, and Windows app management |
| `winandsys/` | Native runtime, Android framework bridge, and Bionic compatibility code |

## Project policies

- [Contributing](CONTRIBUTING.md)
- [Security reporting](SECURITY.md)
- [Code of conduct](CODE_OF_CONDUCT.md)
- [MIT license for original WinAnd code and third-party notices](LICENSING.md)

## Contributing and support

WinAnd is a non-commercial project without a paid support team. Maintainers and
contributors check the repository occasionally, so responses are not guaranteed.

- **Bugs:** Open an Issue so the problem can be tracked. If you can fix it, a
  Pull Request is welcome too.
- **Security issues:** Report suspected vulnerabilities promptly through the
  [private security process](SECURITY.md), not in a public Issue or Discussion.
- **Features and improvements:** Start a Discussion before opening an Issue or
  Pull Request. If you can, try building the improvement yourself and share
  what you learn.

See the [contribution guide](CONTRIBUTING.md) for details.

For general project questions, email [contact@mubarrat.com](mailto:contact@mubarrat.com).

WinAnd is an independent open-source compatibility layer and does not redistribute proprietary Google or third-party application binaries. All trademarks belong to their respective owners.

If you have any copyright, trademark, or licensing concerns regarding anything in this repository, please contact contact@mubarrat.com directly and we will promptly review and address it.
