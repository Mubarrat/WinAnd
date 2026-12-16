# WinAnd support and release checks

WinAnd uses the Windows permissions of the account that runs the process. An
Android package runs with the host rights available to that account. WinAnd
does not provide an Android-style security sandbox. Use external isolation
when you need a separate trust boundary.

## Support matrix

| Area | Current verification |
| --- | --- |
| Windows host | x64 Windows Debug and Release builds using clang-cl and Ninja; Release app-local CRT install verified |
| Package handling | Builds preserve original inputs. Smoke tests cover raw files and split input, and previous fixtures cover APK, XAPK, and AAB metadata |
| Runtime integration | Legacy WinAnd launch and package launch ABI V1/V2. V2 carries direct-run Android manifest launch metadata. CTest uses a fixture DLL for package launch |
| App installation | Per-user, custom directory, and elevated system-wide paths are implemented. Live Settings, Explorer associations, and elevated flows need a clean-VM check |
| Services | Registers trusted background executables for a selected WinAndSys installation. That installation's broker starts and supervises them. |
| Signing | The package reader understands V1 overlays before an aligned PE certificate table. Real Authenticode signing and verification must be checked before a signed release |
| Android compatibility | The ART startup debugger gate passes. Software and JIT first-frame runs are intermittent. The latest JIT run reaches compiled app methods and the execution marker, then faults in `libart.so` during Activity construction before its first frame. An AOT run rendered a first frame before a later ART access violation. The latest full CTest run passed 71/76: `binder_services`, `art_first_frame`, `art_jit_execution`, `art_aot_first_frame`, and `art_hwui_interaction` failed. The Binder failure is in the Android 17 WindowSession out-parameter assertion and was left untouched. Software interaction and ANGLE resize pass; the latest ANGLE interaction gate failed. The host-backed EGL client-buffer surface is not the complete Android SurfaceControl/BLAST/BufferQueue path; native Android `InputChannel`, normal attached ViewRootImpl lifecycle, IME composition, and broad input remain incomplete. Patched ART JIT is not verified end to end. |
| Offline native translation | Optional staged ELF syscall images and FS/GS thunk templates. `app build` prepares and embeds supported x86-64 APK libraries; packaged startup verifies and loads them through the ELF loader. Direct `app run` does not prepare APK native plans on demand |

## Release CRT packaging

Release `winand.exe` and `winand_stub.exe` use the static CRT. App EXEs built
from the stub therefore do not depend on an installed Visual C++ runtime.
WinAndSys DLLs use the dynamic Release CRT; its Release install places the
matching `vcruntime140.dll`, `vcruntime140_1.dll`, and `msvcp140.dll` beside
the runtime DLLs. The install rule is limited to the Release configuration and
does not include Debug CRT files.

Use the Release preset and install the WinAndSys DLL set into a release root:

```powershell
cmake --preset ninja-clang-cl-release
cmake --build --preset build-ninja-clang-release
cmake --install build/winand --config Release --prefix build/release
```

The runtime DLLs and app-local CRT will be under `build/release/winandsys/bin`.
This install rule does not stage the Android system image or other runtime data.

## Building patched ART with WSL

The AOSP x86-64 ART emitter patch is based on pinned source revisions and can
be built with `scripts/build-art-wsl.sh` from Ubuntu 24.04 under WSL. The script
initializes the pinned manifest and syncs only its explicit ART/Soong/Bionic,
system-library, external-library, device-config, host-tool, and required PGO
profile, Abseil, GoogleTest headers, TinyXML2, Rust/C++ bridge, Rust toolchain
and crate sources, ART native dependencies including `libcpu_features`,
dlmalloc, zstd, procinfo, Rust standard libraries, SQLite and host sysroot, and Soong
module-plugin projects in its allowlist;
it does not fetch the full AOSP platform. It uses the 64-bit Soong-only
`module_x86_64` product, avoiding unrelated full-GSI package dependencies. It
builds only `libart` and host `dex2oat`, then restores the source tree to its
original clean ART state. The
sparse checkout's actual disk requirement has not yet been measured.
The script initializes repositories with `repo init --depth=1` to avoid
fetching full project history. Its `dex2oat` output is the Linux host executable
used to compile app bytecode under WSL; it is not the Android target
`dex2oat64` binary.
For the target-only Soong invocation, the script temporarily skips
`service-art`'s latest-API tracking check because that Java library is not an
output target, then restores its blueprint. This does not build or validate
`service-art`. It also temporarily disables the explicit Error Prone check on
the unrelated ART `ahat` host tool; its large Error Prone dependency tree is
not part of this sparse build. The build also excludes the test-only fake
StatsD APEX blueprint, whose fixture configuration is not valid for the
standalone product, and disables the unrelated `com.android.runtime` APEX,
which has product-only dependency requirements. The sparse source includes
`system/sepolicy` for ART APEX file contexts, and shared ART APEX defaults
temporarily receive `min_sdk_version: "Baklava"` for the standalone target.
All changed or hidden AOSP source files are restored on exit.
`WINAND_AOSP_ROOT` must be a sparse checkout. The script reinitializes an
existing allowlisted checkout to the pinned Android 17 release manifest and
reuses its source; it refuses unlisted projects and never deletes existing
source. `WINAND_ART_OUTPUT` and `WINAND_ART_JOBS` override their defaults.

The manual `Patched AOSP ART artifacts` GitHub Actions workflow runs the same
sparse source build on the selected Linux runner. Its disk and memory needs
have not yet been measured; a runner that runs out of space will fail the
build. The standard AOSP full-tree 400 GiB requirement does not describe this
sparse checkout.
Download the `winand-art-prebuilts-<commit>` workflow artifact with GitHub
CLI:

```powershell
gh run list --repo Mubarrat/WinAnd --workflow art-winand.yml --limit 5
gh run download <run-id> --repo Mubarrat/WinAnd `
  --name winand-art-prebuilts-<commit> --dir .\art-prebuilts
```

The downloaded artifact contains `winand-art-prebuilts.tar.gz`. Extract it
into a WSL Linux directory to preserve `dex2oat`'s executable bit, or run
`wsl chmod +x` on the extracted binary when it resides on a Windows-mounted
drive.

```powershell
tar -xzf .\art-prebuilts\winand-art-prebuilts.tar.gz -C .\art-prebuilts
cmake --preset ninja-clang-cl-debug `
  "-DWINAND_PATCHED_ART_DIR=$((Resolve-Path .\art-prebuilts).Path)"
```

Configure WinAnd with `-DWINAND_PATCHED_ART_DIR=<artifact-directory>`. CMake
validates artifact provenance, notices, and SHA-256 values, replaces the
staged APEX `libart.so`, and regenerates its packed native plans. It also
copies the Linux-host `dex2oat` into
`build/winand/winandsys/aosp-tools/linux-x86/`; run that tool only from WSL.
The Linux host `dex2oat` is not invoked by Windows. An opt-in OAT path uses
Android-target `dex2oat64` from the staged system image through
`winand_aot_worker.exe` and caches verified ODEX/VDEX and translation
artifacts. On a cache miss, generation begins after the first frame.
Closing the app cancels active guest-tool processes. With compatible patched
ART, a cache hit verifies and installs the translated app ODEX before startup.
The Breezy Weather DAP test observed execution of the compiled Application
constructor and a software Activity frame. Platform code remains interpreted.
OAT input selection supports ordered code-bearing split APKs and
omits resource-only APKs; a code-bearing split package has not yet passed the
end-to-end DAP gate. JIT startup and compiled ODEX execution are separate checks.
`runtime.optimization.jit_threshold` optionally sets both ART JIT thresholds
from 0 to 65535 for per-app tuning. Zero selects ART's JIT-at-first-use mode,
which compiles synchronously from the interpreter on first entry to a
compilable method; nonzero thresholds use the normal asynchronous hotness
path. The DevTools JIT gate posts a Breezy click after the first frame and
requires Android input dispatch alongside the app-loader execution marker. A
profiled run
reached its first frame in 25.755 seconds with cold host/runtime caches; an
immediate repeat took 8.648 seconds. The cold run measured 8.078 seconds for
framework ELF loading, 4.328 seconds for `JNI_CreateJavaVM`, and 5.500 seconds
for parallel system typeface initialization. The ART source patch now reports
after an app-loader
method returns through the interpreter-to-compiled bridge, including
managed-to-managed JIT dispatch. The DevTools gate requires that marker and
confirmed Android input dispatch. The patched ART binary matches the current
source patch, but the latest JIT run faults in `libart.so` during Activity
construction before first-frame and input verification complete.
`WINAND_ART_VERBOSE_JIT=1` requests ART's
verbose JIT logs; the current Windows log bridge did not expose compiler VLOG
messages in the earlier run.

The sparse checkout's runner disk needs have not yet been measured. The
workflow no longer rejects runners using the full-tree 400 GiB requirement;
choose a runner with enough space for this subset and its build outputs.
The workflow artifact contains AOSP ART `LICENSE` and `NOTICE` files and a
`SHA256SUMS` manifest.

## Offline native preparation

The native C++ executable exposes `aot-plan` and `fips-plan`. AOSP staging runs
these operations for every x86-64 shared library before publishing the staged
tree. They write packed binary sidecars only:

- `.winand-tls.bin` (`WATLS002`) contains source, translated-image, and payload
  hashes plus fixed-width FS/GS instruction and thunk records.
- `.winand-syscalls.bin` (`WASYSP01`) contains source and translated-image
  hashes plus standalone and fused syscall records. A matching `.winand-syscalls.elf`
  is written only when syscall sites exist.
- `.winand-fips.bin` (`WAFIPS02`) records the verified BoringCrypto layout,
  original HMAC, and translated HMACs for both FS modes.

The runtime memory-maps and validates these binary records. It has no JSON
translation-plan fallback. Old JSON-only staging trees must be re-prepared with
`winand_native_prep.exe` before ART startup. The project CMake configuration
fails if it finds Python source files in the repository source tree.

The preparer writes each output through a unique same-directory temporary file,
flushes it, and atomically replaces that individual sidecar. Concurrent runs
therefore do not contend for one shared `.tmp` path. The TLS plan, syscall plan,
and optional translated ELF are still published as separate files, not one
atomic set; their source and image hashes make stale or mixed generations fail
validation when the recorded inputs differ.

The Debug build retains debug symbols. Packed TLS records use fixed-size inline
buffers and ordered linear overlap validation. The loader still verifies hashes
and source bytes and binds the Windows TLS displacements at load time.
The ART bridge discovers the `DT_NEEDED` dependency graph before mapping,
constructs independent dependency-depth waves, and maps/relocates each wave on
up to the configured worker limit (default 16, bounded by host hardware
concurrency). Audit mode stays
serial. ELF initializers run sequentially in dependency-first order. Successful
graph mapping emits `elf.dependency_graph.mapped` with image/wave/worker and
elapsed-time details. A later Breezy Weather DAP launch completed Activity
resume and rendered a software frame; the parallel mapper's performance
benefit has not been isolated in a comparative measurement.
Set `WINAND_PROFILE_ELF=1` to capture dependency discovery, source reads,
sidecar mapping, binary record reading, CNG SHA-256, and remaining validation
time. Graph and phase timings use microseconds; per-image plan timings expose
file I/O, parsing/allocation, hashing, and other validation separately.
Mapped-page faults can be charged to the phase that first touches those pages.

The native preparer uses LLVM objdump. To prepare a library manually:

~~~powershell
build/winand/winandsys/bin/winand_native_prep.exe aot-plan <library.so> --objdump <llvm-objdump.exe>
build/winand/winandsys/bin/winand_native_prep.exe fips-plan <libcrypto.so> [--layout <layout.bin>]
~~~

For stripped BoringCrypto libraries, `WINAND_FIPS_LAYOUT_DIR` may contain a
source-hash-named `.bin` layout from the matching build. The `WALAY001` layout
is 80 bytes: its magic, the original ELF SHA-256, and five little-endian
64-bit symbol addresses. A mismatched layout or original HMAC stops staging.
For extraction-only work, configure with `-DWINAND_AOSP_PREPARE_NATIVE=OFF`.

AOSP staging omits the Android x86-64 AddressSanitizer runtime. WinAnd does
not support its indexed FS instructions. The separate UBSan runtime still
receives a binary plan when present.

After a failed build, staging reuses the completed extraction and libraries
whose source and sidecar hashes match their build receipts. Changing the
image, staging script, tools, notices, or FIPS layouts invalidates this cache.
Successful publication removes the temporary cache. Native plan sidecars are
also cached by each source ELF and preparation policy. A changed patched
`libart.so` causes a new prepared system generation, while unchanged ELF plans
are restored and only changed inputs are prepared again. Cache entries are
hash-validated before their sidecars are restored.

The build keeps a separate extracted image cache in
`build/winand/winandsys/system.extraction-cache`. Changes to native preparation
tools or FIPS layouts reuse the extracted files. A changed image, extraction
tool, notices file, or extraction format invalidates this cache.
The extraction step drops Windows reparse points from the staged Android
tree before copying it into the cache.

For downloaded images, FIPS planning looks up the system `libcrypto.so`
under `symbols/system/lib64/` in the matching CI archive. APEX copies use
their own `symbols/apex/` paths. The planner verifies the mapped ELF bytes
and the original BoringCrypto HMAC.

Clean and Rebuild remove WinAnd build outputs and dependency build stamps.
The downloaded AOSP image, extracted image cache, prepared system tree, and
private DevTools distributions remain in the build directory for reuse.
Deleting the build directory clears its local caches.

Native preparation shows progress per library. It uses up to half the logical
CPUs, with at least one worker. The build budgets 3 GiB of available physical
RAM per worker and reserves 2 GiB for the host when possible.

`winand app build` prepares native plans for x86-64 APK libraries with
the bundled `winand_native_prep.exe` (its plan modes need no winandsys
runtime); `WINAND_NATIVE_PREP` overrides the bundled tool. No winandsys
runtime DLLs are staged beside `winand.exe`. Set `WINAND_LLVM_OBJDUMP`
to use a specific executable. App-bundle capture runs implicitly during
package build when a staged system root (and its sibling runtime bridge)
is available; set `WINAND_CAPTURE_APP_BUNDLE=0` to opt out.
The build embeds the translated image and packed binary plans in the EXE.
At packaged startup, the runtime verifies these records, stages supported
application ELF libraries and plans, and loads them through the existing ELF
loader before VM startup. Packaged builds preserve the package ID and launcher
Activity in the PE version resource; startup extracts APKs and loads the
launcher class through `DexClassLoader`. The bridge creates `LoadedApk`,
invokes its `AppComponentFactory.instantiateClassLoader` hook, and seeds
its class-loader fields with the resulting loaders so app-context creation
does not recreate a loader and invoke the unavailable dex-load PackageManager
reporter. DevTools confirms creation of the app `ContextImpl` and
Application. WorkManager and Breezy Weather database initialization now pass
the earlier SQLite locking failure. After the Bionic CFI dispatcher was
aligned with AOSP behavior for libraries without `__cfi_check`, startup
reaches AndroidX initialization; it skips `ProcessLifecycleInitializer`
because APK provider discovery is unavailable, then completes four other
initializers. Breezy Weather's launcher Activity reaches resume. The focused
first-frame gate draws a 1008×729 Bitmap frame and uploads it to the visible
Win32 host. The interaction gate dispatches the click, opens `SearchActivity`,
observes a changed frame fingerprint, and records a newer Choreographer
`doFrame`. The detached software fallback
dispatches input directly to DecorView when ViewRootImpl has no input pipeline;
it does not create a native `InputChannel`. Windows touch contacts map to Android
multi-pointer events with stable IDs and cancellation for up to 16 contacts.
Pressure is synthetic. Mouse button capture covers left, right and middle.
Modifiers are sampled on the window thread. IME commits use the Windows
result string. Live composition, candidate positioning and hardware touch
remain unverified. Mouse wheel, text, IME, and general
Activity input remain unverified. The runtime pumps the main Looper from synthetic
display-vsync events and requests a software redraw after input. The host copies completed
pixels before presenting, so its `Present(1)` does not hold the Android runtime
worker. Same-process Activity transitions reuse one attached Window. This
bypasses AOSP gralloc and Bitmap pixels still pass through CPU memory; direct
GPU rendering is not implemented.

### Optional ANGLE EGL probes

The repository pins ANGLE chromium_7258#3 for x64 in
`winandsys/angle/`. Install that vcpkg manifest, then configure with
`-DWINAND_ANGLE_PACKAGE_ROOT=<installed-root>` to stage `libEGL.dll`,
`libGLESv2.dll`, `libz.dll`, and ANGLE's copyright notice under `angle/` beside
`winand_art_bridge.dll`. Ordinary CMake configuration does not download ANGLE.
The bridge maps a limited typed EGL/GLES subset as an ART unresolved-symbol
fallback and passes guest-ELF probes. GPU rendering is the default when the
build includes ANGLE (`graphics.renderer` unset or `gpu`); the runtime
initializes ANGLE after the host surface callback and routes HWUI
to a client-buffer EGL surface wrapping swap-chain buffer zero, falling back
to software rendering on failure. Set `graphics.renderer: "software"` to
force the software renderer. DevTools
verifies Breezy's first GPU frame and a resize at the updated client dimensions;
both report zero pixel readbacks. Detach destroys that EGL surface before DXGI
resizes the chain. This is not Android's normal native-window,
SurfaceControl/BLAST, gralloc, or BufferQueue path. Set
`WINAND_HWUI_EGL_DIAGNOSTICS=1` for bounded EGL startup diagnostics.
`winand app run` forwards package ID and launcher metadata through the V2
runtime ABI and stages APK bytes directly; APK native-library preparation is
currently available through `winand app build`, not on-demand direct-run
preparation.

Runtime launch failures are written to inherited standard error when it is
available and otherwise sent to the Windows debugger output stream. They do
not open a modal error dialog; use DevTools or a debugger to inspect failures
from GUI-subsystem packaged executables.

Keep the generated sidecars beside their original libraries and regenerate
them when the libraries change. Fused syscalls use direct-call bridges;
standalone sites keep `ud2` and VEH dispatch. The runtime selects WRFSBASE only
when CPUID and a guarded `SwitchToThread()` round-trip pass. Otherwise it binds
the prepared FS thunks. GS always uses prepared AOT thunks with VEH recovery.
`winand doctor --json` reports `fs_mode` and `syscall_mode` for each runtime.
See the [design and limitations](../docs/design/1-AOT-Translation.md).

Native AOT staging skips AOSP copies of `libc.so`, `libm.so`, `libdl.so`,
`libdl_android.so`, `libstatspull.so`, and `libstatssocket.so`: the ART loader
resolves these names through `libbionic-win.dll`, so it never maps those guest
ELFs. This includes the AOSP bootstrap `libc.so` operations such as
`movl %fs:0x4(%rbx), %eax`. Other unsupported indexed `%fs` operations still
fail preparation with the library, ELF address, and instruction bytes. A
non-WRFSBASE AOT/VEH fallback for those forms remains unimplemented.

CTest registers the C++ native preparation suite when Clang, LLD, and LLVM
objdump are available. The suite checks binary AOT and FIPS plans, rejects a
stale BoringCrypto digest and unsupported FS instructions, and verifies that
preparation emits no JSON plan files. It also covers GS instruction-boundary
recovery and mnemonic parsing for indirect GS calls such as `callq`.

~~~powershell
ctest --test-dir build/winand --output-on-failure -R "native_preparation|elf_execution|guest_fast_path|guest_fs_patch"
~~~

## Runtime services

Register trusted executables under a WinAndSys installation:

~~~powershell
winand service --runtime C:\WinAndSys add C:\Apps\Example.exe --name Example
winand service --runtime C:\WinAndSys list
winand service --runtime C:\WinAndSys start Example
winand service --runtime C:\WinAndSys status Example
winand service --runtime C:\WinAndSys stop Example
winand service --runtime C:\WinAndSys remove Example
~~~

Omit --runtime to use the default registered runtime or the only registered
runtime. Service names are case insensitive and can be reused in other
installations. The broker reads the binary records under WinAndSys/services
at startup and checks for changes while running.

Services run under the broker's Windows user. Adding a service enables it
for the next broker start. Add with --manual to leave it disabled. Start
enables the service and starts the broker if needed. Stop disables it for
future broker starts. Restart requests a fresh process. These changes take
effect asynchronously. A worker can listen to WINAND_SERVICE_STOP_EVENT for
graceful shutdown. The broker closes the worker's job after five seconds
if it still has not exited. Packaged workers inherit the broker's runtime
selection, which an explicit --winandsys argument can override.

Legacy WinAnd.AppService.* registrations remain in the Windows Service
Control Manager until removed there. Register the executable in the desired
runtime to use the broker model.
n## Release verification

- Run `ctest --test-dir <build> --output-on-failure` for the normal suite.
- Run the winand.service_lifecycle fixture to verify broker service isolation.
- Build, inspect, run, install, update and uninstall on clean Windows. Check Start
  menu shortcuts, Windows Settings, associations, locked executable handling,
  and both user and elevated scopes.
- Keep reference EXEs from each published format revision. Verify package bytes
  and ABI compatibility before releasing changes to the stub.
- Verify a genuinely Authenticode-signed EXE in the same process. A stub update
  replaces the original signature with an unsigned build, which must be signed
  again if needed.
- Use `winand doctor` to inspect registered runtimes, or pass
  `--winandsys <directory>` to check one DLL without loading its code.

## Package fuzzing

From an x64 Visual Studio developer prompt with clang-cl on PATH, build the
C++ libFuzzer target with AddressSanitizer. Put representative test fixtures
in the corpus directory.

```powershell
New-Item -ItemType Directory -Force build/fuzz/corpus | Out-Null
$runtime = Join-Path (clang-cl -print-resource-dir) 'lib/windows/clang_rt.asan_dynamic-x86_64.dll'
Copy-Item -LiteralPath $runtime -Destination build/fuzz
clang-cl /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE /DNOMINMAX /D_DISABLE_STRING_ANNOTATION /D_DISABLE_VECTOR_ANNOTATION -fsanitize=fuzzer,address /Icommon/include /Iwinand/winand/include /Fobuild/fuzz/ /Febuild/fuzz/package_fuzz.exe winand/winand/tests/package_fuzz.cpp common/src/package_file.cpp common/src/encoding.cpp winand/winand/src/android_manifest.cpp winand/winand/src/package_archive.cpp winand/winand/src/zip_inflate.cpp /link shlwapi.lib xmllite.lib
build/fuzz/package_fuzz.exe -max_total_time=60 -max_len=1048576 build/fuzz/corpus
```


## CLI automation

Pass `--json` before or after the command name, or use `--format json` or
`--format jsonl`. Standard output contains the command's structured result
directly, without a process-global result envelope. For example, `app build`
returns its `output` and `package` fields, while `doctor` returns host and
runtime fields. Diagnostics, including errors, go to standard error; the
process exit status indicates success or failure. `--format text` selects
human-readable output; `--format auto` uses the command's text presentation.

```powershell
winand inspect app.apk --json
winand runtime list --json
winand doctor --json
winand app build app.apk --json
```

`--json` and `--format` select the same output mode and cannot be combined.
`--quiet` and `--verbose` are mutually exclusive; repeat `-V` to request debug
verbosity. Repeating a scalar option or non-repeatable flag is a parse error
with exit code 2. Repeated vector options such as `--package` remain supported.

Help output stays aligned plain text in text mode. With `--format json` or
`--format jsonl`, help emits a compact object containing usage, commands or
parameters, and global options. `app list`, `runtime list`, and `service list`
render aligned tables in an interactive terminal and tab-separated rows when
output is redirected. JSON inventory output remains command-specific. The
service registry currently records service name, running state, and automatic
start state; it does not expose Binder handles or process IDs.

For `run --json`, select a runtime via an override, sidecar config, or
unambiguous registration. JSON mode returns an error when runtime selection
would require a prompt. Guest output is redirected to standard error, and
arguments after the first literal `--` are passed through to the guest. The
redirect covers Win32 `STD_OUTPUT_HANDLE`, the CLI's CRT descriptor, and the
Universal CRT descriptor used by dynamically linked guest runtime DLLs; the
original handles are restored when the launch finishes.

## Native host and Android engine boundary

The Windows build produces `winand_runtime.dll`, `winand_framework.dll`,
`winand_art_bridge.dll`, and `libbionic-win.dll`. The runtime accepts an existing package launch
ABI and exports `WinAndLaunchV1` as well. The framework DLL owns the HWND, DirectComposition swapchain, message loop, and normalized mouse and keyboard events. It prepares the host HWND while hidden and shows it after presenting the first Android Activity frame; the app icon remains a normal window/taskbar icon, not a splash screen.

The framework loads `winand_art_bridge.dll` from the runtime folder using
`WinAndGetAndroidEngineV1`. The contract in
[`android_engine.h`](../winandsys/winand_framework/include/android_engine.h)
covers startup, the Activity lifecycle, rendering, and event translation.
The current bridge implements ELF dependency inspection and loading up to
the VM startup boundary. The host reports an error if the bridge is unavailable.

The package builder prefers the manifest's `roundIcon` when present, then
falls back to `icon`. It embeds supported icons at 256×256 resolution and reads
PNG and WIC-supported raster icons, plus adaptive icons composed from raster,
solid-color, or simple vector layers. The
vector renderer supports basic filled paths. Gradients, clipping groups,
and theme-dependent drawables may still require a raster icon in the APK or
its density split. WebP decoding depends on the Windows WIC codec.

For timing comparisons, use the same build configuration, runtime tree, and DevTools launch mode. Sum the per-library plan timers and report ART and framework load times separately. Inclusive dependency timings overlap and should not be added together.

## AOSP image staging

The Windows build stages `bin/android/libwinand-unwind.so` and its packed
TLS plan for ART's x86-64 exception handling. The default uses a pinned
Android toolchain archive and stages its notice beside the ELF. Set
`WINAND_ANDROID_UNWIND_ARCHIVE` to use a local x86-64
`libunwind-exported.a`.

The standard CMake presets default to the last Breezy Weather tested Android 17
image, AOSP CI build `17087704`, for target
`aosp_cf_x86_64_only_phone-userdebug` on the
[`aosp-android-latest-release` AOSP CI branch](https://ci.android.com/builds/branches/aosp-android-latest-release/grid?target=aosp_cf_x86_64_only_phone-userdebug&legacy=1).
The image is pinned because the branch status endpoint can temporarily return
no targets. Set `WINAND_AOSP_CI_BUILD_ID` to another numeric build ID to select
a different submitted build; set it to an empty string to query the latest
completed branch build. Google updates this branch at the Q2 and Q4 Android
releases; `aosp-main` no longer receives new CI builds. The matching
Cuttlefish artifact is a ZIP named
`aosp_cf_x86_64_only_phone-img-<build-id>.zip` ([Cuttlefish build guide](https://source.android.com/docs/devices/cuttlefish/get-started)).
CMake downloads that archive from the same CI build and extracts `system.img`
(or `super.img` when provided).
The normal build prepares supported native libraries and binary plans and copies them to
`build/winand/winandsys/bin/android`. It caches the image at
`build/winand/winandsys/aosp-downloads/<branch>/<target>/system.img` and reuses
it on later builds; change `WINAND_AOSP_CI_BUILD_ID` and reconfigure to fetch a
different build. The cache metadata is checked against the configured build ID.
The raw extracted system tree has a content-keyed cache in
`%LOCALAPPDATA%/WinAnd/aosp-cache` (override it with
`WINAND_AOSP_CACHE_DIR`). It is shared across Debug and Release build trees
and survives CMake clean. Its key tracks the source extraction rules, image,
notices, package reader, and extraction tools; relinking the unpacker does not
invalidate it. Prepared-library reuse is keyed to the native preparer sources
and inputs, not the Debug or Release executable bytes. The complete prepared
system tree and its binary plans are also cached by that key, so a clean build
can restore the plans without preparing all system libraries again. Cache
entries are checked against a file-hash manifest before reuse.

To use an existing local image instead, pass `WINAND_AOSP_SYSTEM_IMAGE`.
WinAnd accepts raw ext4 and EROFS images and expands Android sparse images
automatically. A local build from AOSP source is also supported. Staged AOSP
`NOTICE` and `THIRD-PARTY-NOTICES` files are copied into `bin/android` with
their image-relative paths. Pass `WINAND_AOSP_IMAGE_NOTICES` to preserve an
additional notice file from the matching build under its original name.
For an offline build without AOSP staging, configure with
`-DWINAND_FETCH_AOSP_PREBUILTS=OFF`.

```powershell
cmake --preset ninja-clang-cl-debug
cmake --build --preset build-ninja-clang-debug
```

The local-image override is configured with:

```powershell
cmake --preset ninja-clang-cl-debug -DWINAND_AOSP_SYSTEM_IMAGE=C:/aosp/system.img -DWINAND_AOSP_IMAGE_NOTICES=C:/aosp/NOTICE.txt
```

CMake verifies the downloaded extraction tools. The Windows staging step
extracts the system filesystem and the ART, ICU, Conscrypt, tethering, and
statsd APEX packages using those portable tools. EROFS APEX extraction checks
that `fsck.erofs.exe` and its `cygwin1.dll` runtime are staged together, and
retries the Windows `0xc0000142` DLL-initialization failure up to two times.
Other extraction errors fail immediately with the child process output. The
stager restores Android's relative `framework/x86_64/boot*.vdex` and APEX
`javalib/x86_64/boot*.vdex` aliases from parent files when EROFS extraction
omits those symlinks. The `winandsys.aosp_boot_vdex_aliases` CTest covers the
restoration and ensures existing aliases are preserved. The
statsd APEX retains its
`lib64` shared libraries, including `libstats_jni.so` for framework `StatsLog`;
`libstatspull.so` and `libstatssocket.so` continue to resolve through
`libbionic-win.dll`.
It checks the ART ELF architecture and rejects recognized Google app and
APEX names in the system image. Verify the image's provenance and shipped
file licenses separately.
All Windows presets share `build/winand`. Reconfigure with the desired
preset before switching between Debug, Release, and the Android-enabled build.
Extraction tools and staged files live under `build/winand/winandsys`; the
persistent raw extraction and prepared-tree caches remain outside that build
directory.
The extracted system goes to `build/winand/winandsys/system`. The system
framework stays under `framework/`. ART retains its APEX paths under
`apex/com.android.art/`, including `lib64/libart.so` and
`javalib/core-oj.jar`. Any precompiled boot files present in those trees
stay at their original relative paths. The original APEX archives are retained alongside the extracted modules.

The target also copies a small set of development libraries into
`winandsys/bin/android` under the build tree. The selected libraries are
all in that folder. The full staged system tree retains the original paths.
These files are ELF modules. The copy does not resolve their dependencies
or register them as Windows DLLs.

On a machine that cannot download from CMake, set
`WINAND_AOSP_DOWNLOAD_CACHE` to a directory containing the extraction tool
archives and executables. CMake checks cached tools against pinned hashes.

These are Linux Android binaries. The first execution milestone is an
ART adapter that can load ELF and resolve its Bionic dependencies, then
start a VM and call a trivial DEX method. Keep the image's boot classpath,
boot image, and native libraries matched. Rebuild or disable precompiled
boot images when experimenting with a changed classpath.

The first Android Activity additionally needs the Android native JNI
registrations, an application and activity host, service or Binder
implementations for the APIs it actually invokes, a Looper supported by
the host, and a drawing/input surface. A development classpath override
does not supply those native services or guarantee that precompiled ART
images will accept a replacement boot JAR.

## ART startup diagnostics

Use the [headless DevTools adapter](../devtools/README.md) or its VS Code
extension to capture a packaged launch. The adapter reports import results,
startup stages, and failures through DAP. A loopback HTTP API is planned.
Per-app `runtime.loading.gc_threads` can tune ART's parallel GC worker count
from 1 to 32; when omitted, ART uses its host-based default.
`runtime.loading.elf_workers` independently controls parallel ELF mapping and
defaults to 16.

The bridge prefers `android/libart.so` beside its DLL and falls back to
`system/apex/com.android.art/lib64/libart.so` in the staged runtime.
The framework boot classpath includes the virtualization APEX JAR when
present. The guest VFS exposes the staged system aconfig maps and values at
the paths Android normally populates under `/metadata/aconfig`.
Packaged runtime startup leaves IPC uninitialized. The first guest open of a
Binder device resolves the selected WinAndSys directory, opens its SID-scoped
private namespace and validated RuntimeInfo section, and starts or attaches to
`winandsys/bin/winandsys.exe` through a versioned readiness Section and Event.
The broker creates a bounded per-client Section and request/reply Events,
retires Binder state when a client disconnects or exits, and exits after five
idle seconds. The guest Binder device supports the version query, startup
configuration, a read-only 1 MiB mapping, and a bounded subset of
`BINDER_WRITE_READ`. The broker implements the ServiceManager calls
`getService`, `checkService`, `getService2`, `checkService2`, `addService`, and
`listServices`; it routes synchronous peer transactions, translates Binder and
handle objects across processes, and reports service death to registered
recipients. This is not a complete Android Binder driver: Binder FDs, full
reference accounting, all driver commands and ServiceManager methods, and real
framework services remain unsupported. A DevTools launch of Breezy Weather
completes ART initialization, ServiceManager lookup, system and app
`ContextImpl` creation, and the SurfaceComposer BitTube descriptor handoff.
The FD object type matches AOSP, and the guest issues `requestNextVsync`.
With a writable `WINAND_DATA` mount, WorkManager and Breezy Weather database
initialization pass. The Bionic CFI dispatcher now treats DSOs without
`__cfi_check` as unchecked, matching AOSP; this removed the reproduced abort
inside `__cfi_slowpath_diag`. AndroidX Startup skips
`ProcessLifecycleInitializer` because APK provider discovery is unavailable
and completes four other initializers. Breezy Weather's launcher Activity is
created and resumed. The detached software fallback draws DecorView to a
software Bitmap and uploads a 1008×729 frame to the visible Win32 host. The
focused `art_first_frame` and `art_interaction` tests pass. The interaction
test dispatches the click, launches SearchActivity, observes a changed frame
fingerprint, and records a newer Choreographer `doFrame`. Android 17's
attached ViewRootImpl creates/updates a SurfaceControl and BLASTBufferQueue
during traversal; WinAnd's WindowSession does not provide a compositor-backed
SurfaceControl or producer. This fallback does not create a native Android
InputChannel or a real WindowManager/Surface path and does not provide direct
GPU rendering. The full Windows Debug CTest suite passes 61/61. Full
ActivityThread binding/lifecycle and complete display/window services remain
incomplete.
See the [NT namespace and Binder design](../docs/design/2-nt-namespace-binder.md)
for the tested boundary and remaining work.
The Binder observer reads a UUID from `/proc/sys/kernel/random/boot_id`.
WinAnd uses one UUID for the lifetime of each guest process.

### ART VM startup through DevTools

The packaged EXE attempts interpreted ART startup when validated guest GS
translation plans are staged. Use the DevTools adapter to read the
structured import and startup events. In the latest Breezy Weather DAP launch,
ART and framework ELF import resolution passed, framework JNI registration
returned 0, ServiceManager lookup completed, and system and app `ContextImpl`
objects were created. `LoadedApk` uses the APK class loader and invokes the
app component factory hook. The SurfaceComposer BitTube descriptors are
imported and `requestNextVsync` is issued. With writable `WINAND_DATA`, the
WorkManager and Breezy Weather database initialization pass. The Bionic CFI
dispatcher now treats DSOs without `__cfi_check` as unchecked, matching AOSP;
this removed the reproduced abort inside `__cfi_slowpath_diag`. The latest run
skips AndroidX `ProcessLifecycleInitializer` because APK provider discovery is
unavailable, then completes four other initializers. Breezy Weather's launcher
Activity reaches resume. The focused `art_first_frame` test passes.
`art_interaction` dispatches the click, launches SearchActivity, observes a
changed software-frame fingerprint, and records a newer Choreographer
`doFrame`. Android 17's normal attached ViewRootImpl
traversal updates a SurfaceControl and its BLASTBufferQueue; the current
WindowSession has no compositor-backed SurfaceControl or producer. The
software fallback does not verify normal Android surface attachment or direct
GPU rendering. The full Windows Debug CTest suite passes 61/61.
Earlier captures showed a null ServiceManager result caused by
an incorrectly encoded Android 17 `Service` AIDL typed-object envelope. The
statsd APEX staging includes
`libstats_jni.so` and its packed AOT plan, so the earlier missing-library
failure is no longer the current observed blocker.

The ART bridge requires packed `.winand-tls.bin` plans beside `libart.so` and,
when present, the x86-64 UBSan runtime. AOSP staging generates these plans
automatically and copies the matching ART plan into `bin/android` when needed.
The bridge validates the original ELF and all packed record hashes before
loading it. JSON-only plans are not accepted.

### Embedded ART JDWP

Set javaPort to an available loopback port in the DAP launch request.
Use winand/jdwpVersion to verify the endpoint, then use winand/attachJava
to inspect Java threads and suspended stacks. A Breezy Weather launch
returned JDWP 1.8 from Dalvik. This verified debugger connectivity.
Activity startup remains open.

### Runtime regression tests

```powershell
cmake --build build/winand --target libbionic-win_tests winand_elf_tests winand_runtime_tests
ctest --test-dir build/winand --output-on-failure -R 'libbionic-win\.all|winand_runtime\.'
```

The current main build passed all eight configured suites.
That option adds the translation planner test. The ELF fixtures cover
guest GS instructions, inline Linux syscalls, the system linker namespace,
and mapped unwind metadata. The native-window fixture exercises the Windows host.

The libc networking tests cover numeric IPv6 lookup, interface address
enumeration with Android socket families, and DNS query construction.
The interface test allows an empty list on hosts without available addresses.

### Compatibility limits

- Guest process replacement and `vfork` return `ENOSYS`.
- The guest VFS supports process-local directory bind mounts (`MS_BIND`)
  and lazy unmount (`MNT_DETACH`). Other mount modes return `ENOTSUP`.
- The signal tests cover blocked signals delivered to a thread waiting
  in `sigwaitinfo64`. Asynchronous delivery to unblocked remote threads
  remains unsupported.
- Guest `user.*` extended attributes require host filesystem support.
  Privileged Linux namespaces are unavailable.
- Stream scanning supports decimal integer conversions with field widths,
  length modifiers, and assignment suppression.

If the linker reports permission denied while writing a runtime DLL, close
the WinAnd app using that DLL before rebuilding.
