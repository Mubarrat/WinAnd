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
Windows process without a separate Android virtual machine. Breezy Weather
reaches Activity resume, and the first-frame and search-click interaction tests
pass through the software fallback. Broad app compatibility and the full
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

**Current status:** DevTools verifies Breezy Weather creating and resuming its
launcher Activity. The first-frame and interaction gates pass: clicking “Add a
new location” launches `SearchActivity`, produces a changed software-frame
fingerprint, and completes a newer `Choreographer.doFrame`. The latest full
source-only Windows Debug CTest run passes 58/60: `winand.service_lifecycle`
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
| ART and app launch | ART creates the VM with app JIT enabled when configured, and the opt-in `runtime.optimization.mode: "aot"` path generates and caches app ODEX/VDEX artifacts after the first Activity frame. A cache-hit launch selects executable ODEX and enters a compiled Breezy Weather constructor. Boot classes remain interpreted because the staged boot OAT read-barrier state differs from the Windows runtime. The pinned patched ART artifact was rebuilt with matching provenance. The latest JIT run logs compiled app methods and presents a software frame, then faults in `NterpGetInstanceFieldOffset` with `r15 = 0`; the DevTools JIT gate fails and runtime stability remains unverified. An AOT run also rendered a frame before a later ART access violation. |
| Universal guest execution (WUGE) | The goal is coherent execution of static ELF and dynamically generated or modified guest code through shared translation, publication, invalidation, and generation-aware dispatch. Current dynamic translation and publication hooks are partial and rely on the transitional ART adapter. An ART metadata adapter for PC mapping, stack walking, exceptions, GC, and deoptimization is planned. Stock ART JIT execution and boot-image code execution are not yet verified; app JIT remains unsafe and opt-in. |
| Rendering and input | Win32 mouse, wheel, keyboard, character, and IME input conversion is implemented. The software Breezy interaction gate passes through the detached DecorView fallback and advances Choreographer. GPU mode renders Breezy HWUI through ANGLE/D3D11 directly into the DirectComposition swap-chain buffer; the resize gate passes with `readbacks=0`, while the latest GPU interaction gate fails before confirming Android input dispatch, location-search launch, and the next frame. Software mode remains supported. Normal attached ViewRootImpl input and the Android SurfaceControl/BLAST/BufferQueue path are still incomplete. |
| Binder and services | The out-of-process broker implements a tested subset of Android 17 Binder transport and framework services. It also has a tested bounded desktop Section/Event channel and in-memory task/window state, but framework launch/window transactions do not yet use that state. The Binder driver, service coverage, FD/reference semantics, and WindowManager integration remain partial. |
| GPU and JIT | ANGLE chromium_7258#3 can be staged beside the runtime. GPU mode initializes HWUI on ANGLE/D3D11 and presents directly to the host swap chain without CPU pixel readback; Breezy resize passes, while the latest GPU interaction gate fails. This uses a host-backed EGL client-buffer surface, not a complete Android native-window/BufferQueue implementation. The patched ART cache-hit test executes a compiled Breezy Weather constructor. The current pinned ART rebuild matches the source patch. The latest JIT run reaches compiled app methods and presents a software frame, then faults in `libart.so` with `r15 = 0`. |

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
sites keep the `ud2` VEH path. `%fs` uses WRFSBASE only after CPU and Windows
thread-switch checks pass; otherwise the runtime binds AOT thunks. `%gs` uses
AOT thunks with VEH recovery. Staging also captures the framework library
graph into a canonical `framework-bundle.bin` snapshot (post-relocation,
pre-initializer images at fixed guest arena bases with a recorded fixup
table); launch memory-maps and restores it instead of re-running
relocation/translation, with automatic pristine fallback on any mismatch.
AOSP libc/libm are provided by `libbionic-win.dll`
and are not loaded as guest ELF files. See the
[native translation design](docs/design/1-AOT-Translation.md) for limits and
integrity details.

### Build the WinAnd ART binaries

`art-winand.patch` is a deprecated transitional ART-specific mechanism. The
current pinned ART build still requires it, and its revision and artifact
provenance checks remain active until WUGE can translate and safely dispatch
unmodified ART JIT code. The external WUGE goal is universal dynamic guest-code
execution and coherence, including an ART-specific metadata adapter. WUGE
provides WinAnd-managed mapping identities and
explicit JIT publication/invalidation hooks for shared file aliases. Queries
authorize only ranges translated in one code-range generation; republishing a
neighboring method preserves unaffected ranges and their generations. The
published spans stay sorted and adjacent spans in the same generation are
coalesced, so range queries and dynamic syscall trap validation use binary
search instead of scanning every published method. The
transitional ART runtime calls the hooks before code-cache reuse and after
stack maps and roots are committed. When a translator is registered,
`mprotect` gaining execute permission reuses an already translated backing
range when contiguous published spans fully cover it, including adjacent
methods with different generations, or translates and seals new code before
making it executable; rejected translation restores the source bytes and
leaves the mapping non-executable.
Executable-to-writable transitions also invalidate the
backing object. The ART bridge rewrites supported read-only absolute FS
operations within Bionic TLS slots into same-length Windows TEB TLS accesses.
`SYSCALL` instructions become UD2 traps routed to WinAnd's Linux syscall
dispatcher. Indexed or RIP-relative FS accesses, stores, GS operations, and
direct FS/GS-base instructions fail publication; offline native preparation
also rejects direct base instructions. Range invalidation removes dynamic trap
sites whose two-byte instruction overlaps the invalidated backing bytes and
preserves traps for unchanged published methods under their range generations.
Executable aliases created after publication receive trap entries for already
translated syscall sites in
the newly executable range.
The handler reads a trap registration and its published range generation in
one consistent registry snapshot. Dynamic syscall
translation accepts only the unprefixed two-byte x86-64 encoding; other forms
fail publication because the trap must resume at the exact following guest PC.
Windows integration tests cover translation through shared mappings,
publication and execution, plus the `mprotect` transition and failure rollback.
The ART JIT adapter now supplies the x86-64 optimizing backend's instruction
byte count separately from the full code allocation, which can include a
constant area. Publication tracks the full allocation while translation
decodes only the instruction range. This boundary currently comes from the
transitional ART patch, not a generic runtime-neutral contract. The AOSP
reference's production JIT writes each method through a separate writable code
alias and does not change the executable alias's protection for each method.
The pinned ART source has an internal `JitCodeCache::Commit` point after code
and metadata are committed but before the entrypoint is updated. This limited
adapter does not support unmodified ART JIT or provide a generation-aware
dispatcher. See
[the WUGE design](docs/design/6-Unified-Guest-Execution.md) for status and
removal gates. The patch is pinned to the AOSP manifest and
`platform/art` revisions recorded in [the ART design](docs/design/1-AOT-Translation.md). To build its
x86-64 `libart.so` and Linux-host `dex2oat` yourself, use Ubuntu 24.04 under
WSL. The script initializes the pinned AOSP manifest and syncs only the ART,
Soong, Bionic, required system/external library, device-config, and host-tool
projects plus the required Abseil, Go comparison, GoogleTest headers, TinyXML2,
Rust/C++ bridge, PGO profile, Rust toolchain and crate sources, ART native
dependencies including `libcpu_features`, dlmalloc, zstd, procinfo, Rust standard
libraries, SQLite and host sysroot, Soong executor,
and module-type plugin projects listed in the script.
It does not sync the full Android platform source tree. It uses AOSP's 64-bit
Soong-only `module_x86_64` product so ART
compilation does not require the unrelated full GSI and Virtualization package
graph. It installs missing Ubuntu build prerequisites with `sudo`,
applies and reverts the patch safely, and writes the binaries plus AOSP notices
and SHA-256 checksums under
`build/art-prebuilts/` in the WinAnd checkout:

During this target-only build, the script temporarily disables Soong's
`service-art` latest-API tracking check because that unrelated Java library is
not an output target. It restores the AOSP blueprint on exit; this does not
validate or produce `service-art`. It also disables explicit Error Prone
execution for ART's unrelated `ahat` host tool, whose Error Prone implementation
is outside the sparse build inputs, and excludes the ART fake StatsD APEX
fixture that has test-only properties invalid for this standalone product.
It also disables the unrequested `com.android.runtime` APEX while Soong checks
the target modules. The sparse checkout includes `system/sepolicy` for ART
APEX file contexts, and the script temporarily sets `min_sdk_version` to the
active `Baklava` codename on shared ART APEX defaults. All source changes are
restored on exit.

```bash
bash scripts/build-art-wsl.sh
```

Run it from the WinAnd repository root in WSL.

Set `WINAND_AOSP_ROOT` to select a sparse AOSP source directory,
`WINAND_ART_OUTPUT` to select the artifact directory, and `WINAND_ART_JOBS` to
set build parallelism. The script refuses to reuse a checkout containing
projects outside its allowlist and will not delete existing source. The first
run downloads that subset and can still take time; the exact disk requirement
for the sparse build has not yet been measured. Existing allowlisted checkouts
are reinitialized to the pinned Android 17 release manifest and reused;
`repo init --depth=1` limits
project history to shallow clones.

The patched files are available in three ways:

1. Run `bash scripts/build-art-wsl.sh` locally from the WinAnd repository root
   in WSL.
2. If the local build is unavailable, open the repository's [Patched AOSP ART
   artifacts workflow](https://github.com/Mubarrat/WinAnd/actions/workflows/art-winand.yml)
   and download the `winand-art-prebuilts-<commit>` artifact from its latest
   successful run.
3. If that artifact is unavailable, fork WinAnd, manually run the same workflow
   in the fork, and download the artifact from that run.

Each route produces the same versioned artifact set with `libart.so`, Linux
host `dex2oat`, provenance, checksums, and notices. Keep the files from one
artifact together so CMake can validate their matching revisions and hashes.

To stage patched ART with the regular Windows build, point CMake at the
downloaded or locally generated artifact folder. The local build script writes
to `build/art-prebuilts` by default:

```powershell
$art = (Resolve-Path .\build\art-prebuilts).Path
cmake --preset ninja-clang-cl-debug "-DWINAND_PATCHED_ART_DIR=$art"
cmake --build --preset build-ninja-clang-debug
```

CMake verifies the manifest, ART base commit, patch hash, artifact checksums,
licenses, and x86-64 ELF headers. It substitutes `libart.so` before producing
the normal packed WinAnd plans and caches. The Linux `dex2oat` executable is
staged separately under `build/winand/winandsys/aosp-tools/linux-x86/` for use
from WSL; Windows does not execute this Linux binary. By default, ART starts in interpreter mode.

To build an unpatched ART artifact set for WUGE development, select the
unpatched source mode in WSL. It writes to a separate directory and does not
apply or hash `art-winand.patch`:

```bash
WINAND_ART_SOURCE_STATE=unpatched bash scripts/build-art-wsl.sh
```

Then configure Windows with the resulting artifact directory:

```powershell
$art = (Resolve-Path .\build\art-prebuilts-unpatched).Path
cmake --preset ninja-clang-cl-debug "-DWINAND_UNPATCHED_ART_DIR=$art"
cmake --build --preset build-ninja-clang-debug
```

The unpatched override is mutually exclusive with `WINAND_PATCHED_ART_DIR`.
Its metadata and hashes validate artifact consistency but do not prove source
cleanliness or unpatched JIT compatibility. Patched ART remains the default
until the unmodified JIT path passes the WUGE execution and metadata gates.

The patched runtime can opt into app JIT with `runtime.optimization.jit`.
`runtime.optimization.jit_threshold` optionally sets ART's warmup and optimize
thresholds together (an integer from 0 to 65535); when omitted, ART keeps its
own defaults. At zero, ART's JIT-at-first-use mode compiles synchronously from
the interpreter on first entry to a compilable method; nonzero thresholds use
ART's asynchronous hotness path. Lower values increase compile work. JIT does
not remove cold class-loading work. The ART patch now emits its JIT execution
marker after app-loader code returns through `ArtInterpreterToCompiledCodeBridge`,
covering direct managed calls. The latest DevTools run logged compiled app code
and a rendered frame, then faulted in `libart.so`; the CTest JIT gate failed, so
this is not a stable runtime result. An earlier startup profile took 25.755
seconds with cold host/runtime caches and 8.648 seconds on immediate repeat.
Framework ELF load,
ART VM initialization, and typeface initialization dominate these profiles;
see [support diagnostics](winand/SUPPORT.md#art-startup-diagnostics). Native
staging also rejects unsupported indexed `%fs` instruction forms rather than
silently leaving them untranslated.

## Build and test on Windows

Open an x64 Visual Studio developer prompt with the Windows SDK, clang-cl, Ninja, and CMake 3.24 or newer available.

If configuration fails in `ValidatePatchedArt.cmake` with an
`art_patch_sha256` mismatch, the cached `WINAND_PATCHED_ART_DIR` points to ART
artifacts built from a different revision of `art-winand.patch`. The regular
Windows configure/build does not apply the ART patch; it validates any
prebuilt ART directory supplied through that cache variable. Keep that check
enabled. To compile WinAnd without staging AOSP artifacts or using patched ART,
reconfigure the existing build directory with AOSP staging off and the ART path
empty:

```powershell
cmake -S . -B build/winand `
  -DWINAND_FETCH_AOSP_PREBUILTS=OFF `
  -DWINAND_PATCHED_ART_DIR=""
cmake --build build/winand --parallel
```

Run the configure command before building; setting `WINAND_PATCHED_ART_DIR`
only during a later build does not clear its cached value. For an Android app
runtime build, keep AOSP staging enabled and point `WINAND_PATCHED_ART_DIR` at
artifacts whose metadata and checksums match the current patch. Do not bypass
the provenance check or edit its recorded hash.

This is a source-only build: it compiles WinAnd but does not stage the Android
system image, framework libraries, or ART artifacts, so it cannot launch an
Android app. To run apps, build or download the pinned ART artifact set
described above and configure with its matching `art-winand.patch` revision.
Do not edit generated metadata or disable provenance validation to work around
a mismatch.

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
surface pipeline. WUGE still depends on the transitional ART patch; translating
unmodified ART JIT output, supporting its runtime metadata, and safely
reclaiming invalidated code remain open. See the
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
- [MIT license for original WinAnd code and third-party notices](LICENSE.md)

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
