# WinAnd support and release checks

WinAnd uses the Windows permissions of the account that runs the process. An
Android package runs with the host rights available to that account. WinAnd
does not provide an Android-style security sandbox. Use external isolation
when you need a separate trust boundary.

## Support matrix

| Area | Current verification |
| --- | --- |
| Windows host | x64 Windows debug builds using clang-cl and Ninja |
| Package handling | Builds preserve original inputs. Smoke tests cover raw files and split input, and previous fixtures cover APK, XAPK, and AAB metadata |
| Runtime integration | Legacy WinAnd launch and package launch ABI V1. CTest uses a fixture DLL for package launch |
| App installation | Per-user, custom directory, and elevated system-wide paths are implemented. Live Settings, Explorer associations, and elevated flows need a clean-VM check |
| Services | Windows SCM registration, startup, recovery, status, start, stop, restart, and removal. The elevated lifecycle test below is opt-in |
| Signing | The package reader understands V1 overlays before an aligned PE certificate table. Real Authenticode signing and verification must be checked before a signed release |
| Android compatibility | Native x86-64 ELF fixtures execute on the Windows host. The main build loads staged AOSP CI `libart.so` with the guest unwinder. ART VM startup and Android Activity rendering remain open |

## Windows services

Register a trusted background executable from an elevated prompt:

```powershell
winand service add "C:\Program Files\WinAnd\Apps\Example.exe" --name Example
winand service start Example
winand service status Example
winand service stop Example
winand service remove Example
```

Services start automatically by default. Use `--manual` for on-demand startup.
The executable runs under Windows LocalService in session 0. Give that
account access to the executable and its dependencies, and place the service
host and executable in directories ordinary users cannot modify. Background
apps should have a runtime configured without interactive prompts. A child
can open the event named in `WINAND_SERVICE_STOP_EVENT` for graceful shutdown.
After five seconds during an explicit stop, WinAnd terminates the remaining
process tree if needed.

## Release verification

- Run `ctest --test-dir <build> --output-on-failure` for the normal suite.
- In a disposable elevated Windows VM configure with
  `-DWINAND_TEST_WINDOWS_SERVICES=ON` and run `winand.service_lifecycle`.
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

Pass `--json` before or after the command name. Standard output contains one
UTF-8 JSON object. Successful results include `"ok": true` and any
command-specific fields. Errors include `"ok": false`, `"error"`, and
`"exit_code"`. The process exit status still indicates success or failure.

```powershell
winand inspect app.apk --json
winand runtime list --json
winand doctor --json
winand app build app.apk --json
```

For `run --json`, select a runtime via an override, sidecar config, or
unambiguous registration. JSON mode returns an error when runtime selection
would require a prompt. Guest output is redirected to standard error, and
arguments after the first literal `--` are passed through to the guest.

## Native host and Android engine boundary

The Windows build produces `winand_runtime.dll`, `winand_framework.dll`,
`winand_art_bridge.dll`, and `libbionic-win.dll`. The runtime accepts an existing package launch
ABI and exports `WinAndLaunchV1` as well. It owns the HWND, DirectComposition
swapchain, message loop, and normalized mouse and keyboard events.

The framework loads `winand_art_bridge.dll` from the runtime folder using
`WinAndGetAndroidEngineV1`. The contract in
[`android_engine.h`](../winandsys/winand_framework/include/android_engine.h)
covers startup, the Activity lifecycle, rendering, and event translation.
The current bridge implements ELF dependency inspection and loading up to
the VM startup boundary. The host reports an error if the bridge is unavailable.

The package builder reads PNG and WIC-supported raster icons, plus adaptive
icons composed from raster, solid-color, or simple vector layers. The
vector renderer supports basic filled paths. Gradients, clipping groups,
and theme-dependent drawables may still require a raster icon in the APK or
its density split. WebP decoding depends on the Windows WIC codec.

## AOSP image staging

Download the system image artifact from a successful x86-64 non-GMS build
on [AOSP CI](https://ci.android.com/), such as the `gsi_x86_64-user` target
on an AOSP GSI branch. Record the branch, target, build ID, artifact name,
and SHA-256. Extract `system.img` if the artifact comes in a ZIP. WinAnd
accepts raw ext4 and EROFS images and expands Android sparse images
automatically. A local build from AOSP source is also supported. Use the
optional notices argument to stage notices from the matching build.

```powershell
cmake --preset ninja-clang-cl-aosp-debug -DWINAND_AOSP_SYSTEM_IMAGE=C:/aosp/system.img -DWINAND_AOSP_IMAGE_NOTICES=C:/aosp/NOTICE.txt
cmake --build --preset build-ninja-clang-aosp-debug --target aosp_prebuilts
```

CMake verifies the downloaded extraction tools. The Windows staging step
extracts the system filesystem and ART APEX using those portable tools.
It checks the ART ELF architecture and rejects recognized Google app and
APEX names in the system image. Verify the image's provenance and shipped
file licenses separately.
All Windows presets share `build/winand`. Reconfigure with the desired
preset before switching between Debug, Release, and the Android-enabled build.
Extraction tools and staged files live under `build/winand/winandsys`.
The extracted system goes to `build/winand/winandsys/system`. The system
framework stays under `framework/`. ART retains its APEX paths under
`apex/com.android.art/`, including `lib64/libart.so` and
`javalib/core-oj.jar`. Any precompiled boot files present in those trees
stay at their original relative paths. Other APEX packages are retained
as archives for future classpath resolution.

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

The bridge first looks for `android/libart.so` beside its DLL, then for
`system/apex/com.android.art/lib64/libart.so` in the staged runtime. The
import audit walks the dependency graph before running ELF constructors.
On a normal launch, the bridge reports the loaded ART path, the completed
import and initializer checks, and the observed VM startup blocker.
If an audit reports unresolved symbols, open the **Full report** path at the top
of the dialog. The complete report is also written to stderr and Windows
debug output. An import listed with multiple libraries needs to be available
to each of those callers.

### Staged library import audit

Set `WINAND_ANDROID_SO_AUDIT` to a staged library's filename before launching
WinAnd to audit that library before running its constructors. These results
are for AOSP CI build 16968706 (Android 17, x86-64).

| Library | Unresolved imports |
| --- | --- |
| `libart.so` and `libsqlite.so` | None |
| `libandroidfw.so` and `libhwui.so` | None |
| `libopenjdk.so` | None |

The staging script extracts the Android ICU APEX alongside ART so the loader
can find its native libraries. An import audit verifies ELF symbol resolution.
VM startup and Activity launch require separate verification.
WinAnd resolves the process and mount entry points. Guest process
replacement, vfork, and Linux mount operations still return ENOSYS.

### Runtime regression tests

Run the focused suite from a configured x64 clang-cl build directory.

```powershell
cmake --build build/winand --target libbionic-win_tests winand_elf_tests winand_runtime_tests
ctest --test-dir build/winand --output-on-failure -R 'libbionic-win\.all|winand_runtime\.'
```

The ELF and native-window tests use locally built fixtures. The staged ART
audit exercises the real Android library graph. All eight configured
CTest suites passed in `build/winand`, including the four focused suites
for libc, framework handoff, ELF execution, and a native guest window.

The libc tests cover file allocation and transfer, allocator statistics,
binary128 conversion and scaling, thread CPU time, reentrant user and group lookups,
caller-owned mount records from `getmntent_r`, and hostname lookup. The
inotify tests cover directory events and watch removal. The implementation
currently supports Windows-backed directories and a subset of Linux event
masks. The account lookups use WinAnd's guest account table. The signal tests exercise
blocked signals directed to a guest thread waiting in `sigwaitinfo64`.
Asynchronous delivery to an unblocked remote thread remains unsupported.
The ELF fixtures verify SysV variadic scanning and discovery of mapped
`PT_GNU_EH_FRAME` metadata through `dl_iterate_phdr`.

### ART VM startup probe

With the guest unwinder configured, the main build resolves the initial ART
import graph and runs its ELF constructors. Set `WINAND_ART_VM_PROBE=1` in
the launch environment to attempt VM initialization with the same build.
On AOSP CI build 16968706, the probe loads `libartpalette-system.so`
and passes ART's anonymous mapping tail trim and the observed x86-64 TLS
loads. WinAnd allows ART to protect inactive pages below the Windows stack
growth guard. A stack sample places the current startup stall in the
abort path of ART's `Thread::InitCpu`. The staged x86-64 binary calls
`arch_prctl(ARCH_SET_GS, ...)` and then reads the ART thread pointer
through GS. Windows uses GS for its Thread Environment Block. WinAnd
currently supports querying and restoring its managed guest FS base.
Guest GS operations return `ENOTSUP`.
Guest `user.*` extended attributes use Windows filesystem extended attributes.
The host filesystem must support them, and privileged Linux namespaces are
unavailable. The stream
scanner currently supports decimal integer conversions with field widths,
length modifiers, and assignment suppression. Before claiming ART startup, verify that
`JNI_CreateJavaVM` succeeds with matching boot artifacts and that the VM
can invoke a small DEX method. A visible Activity in an offline APK is the
next app-level check.

If the linker reports permission denied when writing a runtime DLL, close
the WinAnd app using that DLL before rebuilding. A separate CMake build
directory also lets you run the fixture suite while an app is open.
