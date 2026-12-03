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
| Android compatibility | Native x86-64 ELF fixtures execute on the Windows host. The main build loads staged AOSP CI `libart.so` with the guest unwinder. Interpreted ART VM startup and shutdown pass. Android Activity rendering remains open |
| Offline native translation | Optional staged ELF syscall images and FS/GS thunk templates. APK native-library integration remains incomplete |

## Offline native preparation

The Debug build optimizes translation-plan JSON parsing while retaining debug
symbols. AOT removes instruction scanning and thunk generation for prepared
sites. Packed TLS records use fixed-size inline buffers and ordered linear
overlap validation, avoiding per-record byte-buffer allocations and a temporary
sort. Plan hashes, source-byte checks, and host TLS binding still run on each
launch. This change has not yet been measured against a full Breezy Weather
launch.
The ART bridge discovers the `DT_NEEDED` dependency graph before mapping,
constructs independent dependency-depth waves, and maps/relocates each wave on
up to eight workers (bounded by host hardware concurrency). Audit mode stays
serial. ELF initializers run sequentially in dependency-first order. Successful
graph mapping emits `elf.dependency_graph.mapped` with image/wave/worker and
elapsed-time details. This code builds and the focused runtime C++ tests pass,
but the attempted Breezy Weather DAP launch did not complete, so a full ART
launch and measured speedup have not been verified.
Set WINAND_PROFILE_ELF=1 to capture sidecar mapping, decoding and parsing,
CNG SHA-256, and the remaining validation time in microseconds. Mapped-page
faults can be charged to the phase that first touches those pages. The
staging build emits compact binary TLS plans. For an existing staging tree,
use `prepare_guest_tls.py --pack-existing <paths>` to pack complete verified
JSON plans without invoking the disassembler.

The AOSP staging build runs native preparation automatically before publishing
the extracted tree. It requires Python 3 and LLVM objdump. Set
WINAND_FIPS_LAYOUT_DIR to a directory containing matching BoringCrypto layouts
named <original ELF SHA-256>.json when the stock libraries lack the required range exports or the supported digest accessor.
A missing layout, mismatched original digest, or unsupported instruction
stops staging. For extraction-only work, configure with
-DWINAND_AOSP_PREPARE_NATIVE=OFF.

For an existing staged tree, run the translation tool explicitly from the
repository root with Python 3 and LLVM objdump.

~~~powershell
python winandsys/winand_runtime/tools/prepare_guest_tls.py build/winand/winandsys/system build/winand/winandsys/bin/android --prepare-all --objdump llvm-objdump
~~~

`winand app build` prepares syscall images for x86-64 APK libraries
automatically. LLVM objdump must be on `PATH` when a library has candidate
syscall bytes. Set `WINAND_LLVM_OBJDUMP` to use a specific executable.
The build embeds the resulting artifacts in the EXE. Runtime consumption of
these artifacts is pending.

Keep the generated sidecars alongside their original libraries and regenerate
them when the libraries change. For stripped BoringCrypto images, integrity
preparation requires a source-hash-bound layout from the matching build.
See the [design and limitations](../docs/design/1-AOT-Translation.md).

CTest registers the C++ native preparation suite when Python 3, Clang,
LLD, and LLVM objdump are available. The test executable builds an APK through the CLI and exercises the staged
preparation scripts on temporary ELF and APK fixtures.

~~~powershell
ctest --test-dir build/winand --output-on-failure -R "native_preparation|elf_execution|guest_fs_patch"
~~~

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
ABI and exports `WinAndLaunchV1` as well. The framework DLL owns the HWND, DirectComposition swapchain, message loop, and normalized mouse and keyboard events. It opens the host window after the engine reports a successful session start.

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

For timing comparisons, use the same build configuration, runtime tree, and DevTools launch mode. Sum the per-library plan timers and report ART and framework load times separately. Inclusive dependency timings overlap and should not be added together.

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
extracts the system filesystem and the ART, ICU, Conscrypt, and tethering APEX packages using those portable tools.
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

The bridge prefers `android/libart.so` beside its DLL and falls back to
`system/apex/com.android.art/lib64/libart.so` in the staged runtime.

### ART VM startup through DevTools

The packaged EXE attempts interpreted ART startup when validated guest GS
translation plans are staged. Use the DevTools adapter to read the
structured import and startup events. In the verified Breezy Weather run,
ART and framework ELF import resolution passed, the VM started, framework
JNI registration returned 0, and the main Looper was prepared.
System context creation failed with a boot-class-loader
NoClassDefFoundError. The exception did not expose the class name.

Generate the plans using the commands below and copy each generated JSON
beside its corresponding ELF with the suffix .winand-gs.json. For example,
the plan for libart.so goes in bin/android/libart.so.winand-gs.json when
that is the selected ELF. The sanitizer plan belongs beside the sanitizer
ELF in system/lib64. The bridge validates both plans against the ELF bytes.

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
