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

### Legacy ELF import audit

Set `WINAND_ANDROID_SO_AUDIT` to a staged library filename before launching
WinAnd. The audit checks strong imports across its dependency graph before
running constructors. The dialog shows the **Full report** path. The
complete symbol list also goes to stderr and Windows debug output.

| Library audited | Unresolved strong imports |
| --- | --- |
| `libart.so` | 0 |
| `libandroid.so` | 0 |
| `libandroid_runtime.so` | 0 |

The main-build audits used AOSP CI build 16968706 (Android 17, x86-64). The extracted tethering APEX supplies
the connectivity library required by `libandroid.so`.
`android_getaddrinfofornet` supports the default network. Explicit network
IDs and socket marks return `EAI_SYSTEM` with `ENOTSUP`.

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

### ART VM startup probe

With the guest unwinder configured, generate plans using Python and
`llvm-objdump` and launch WinAnd from the same prompt.

```powershell
$runtime = 'build/winand/winandsys'
$planner = 'winandsys/winand_runtime/tools/plan_guest_gs.py'
$env:WINAND_ART_GS_PLAN = python $planner "$runtime/bin/android/libart.so" --cache "$runtime/translated"
$env:WINAND_ART_UBSAN_PLAN = python $planner "$runtime/system/lib64/libclang_rt.ubsan_standalone-x86_64-android.so" --cache "$runtime/translated"
$env:WINAND_ART_VM_PROBE = '1'
```

The bridge checks the ELF SHA-256 before applying each plan. On AOSP CI
build 16968706, the interpreted probe returned successfully from
JNI_CreateJavaVM and DestroyJavaVM returned 0. The main-build ELF audits
passed for libart.so and libjavacore.so. The JNI probe returned 42 from DexProbe.answer in both a standalone DEX and an APK-format fixture containing classes.dex. The fixture exercises ART class loading through the probe classpath. The packaged EXE probe also returns 42 through the normal Windows launcher. JIT behavior and a visible Activity remain unverified.
To run the optional DEX check, generate a fixture with
winandsys/winand_runtime/tools/make_dex_probe.py and make the output file
read-only in Windows. Use a .dex output for a standalone fixture or .apk for a ZIP containing classes.dex. Set WINAND_ART_DEX_PROBE to its guest path, such as
/mnt/f/Projects/WinAnd/build/winand/dex-probe.dex, before launching the
interpreted probe. The result should include DexProbe.answer returned 42.

To exercise the packaged launcher, generate the .apk fixture, build it
with winand app build, and set WINAND_ART_DEX_PROBE to package. Launch the
resulting EXE with --winandsys pointing at the staged bin folder.
The probe temporarily stages the embedded APK as read-only and reports
DexProbe.answer returned 42 before exiting with status 50 because the
Activity host remains unavailable. Redirect stderr to capture the result.

Set WINAND_ART_FRAMEWORK_PROBE=1 alongside the interpreted VM settings to
load libandroid_runtime.so and run its ELF initializers before creating the
VM. On AOSP CI build 16968706, the initializers returned, JNI_CreateJavaVM
succeeded, and DestroyJavaVM returned 0. This check covers native library
initialization. Use WINAND_ART_FRAMEWORK_PROBE=2 to add framework.jar to the boot classpath and call registerFrameworkNatives after VM creation. On the same AOSP build, registration and shutdown both returned 0. The probe also prepared the main Looper and constructed ActivityThread on the launch thread. With the matching Conscrypt APEX staged, the framework resource probe also resolved android.R.string.ok from framework-res.apk. Application binding and Activity startup remain open.

To check a real APK class, use the package probe with framework mode 2 and
set WINAND_ART_ACTIVITY_PROBE to the launcher_activity reported by
winand app inspect --json. This checks class loading and the Activity
superclass and attempts to construct the Activity. The Breezy Weather 6.2.2
probe constructed its MainActivity. System context creation still raises
NoClassDefFoundError, and application binding and Activity rendering remain open.

### Runtime regression tests

```powershell
cmake --build build/winand --target libbionic-win_tests winand_elf_tests winand_runtime_tests
ctest --test-dir build/winand --output-on-failure -R 'libbionic-win\.all|winand_runtime\.'
```

The current main build passed all eight configured suites. For a translation planner test, configure `WINAND_GS_ELF`.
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
