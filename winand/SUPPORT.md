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
| Android compatibility | The native host and framework bridge build. Android execution requires an ART engine adapter and matching Android userspace, which are outside the verified matrix |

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

The Windows build produces `winand_runtime.dll`, `winand_framework.dll`, and
`libbionic-win.dll` together. The runtime accepts an existing package launch
ABI and exports `WinAndLaunchV1` as well. It owns the HWND, DirectComposition
swapchain, message loop, and normalized mouse and keyboard events.

The framework loads `winand_art_bridge.dll` from the runtime folder. That
adapter must export `WinAndGetAndroidEngineV1` and implement the contract in
`winandsys/winand_framework/include/android_engine.h`. It owns ART startup
and the Android lifecycle, rendering, and event translation. WinAnd does
not include a Windows ELF loader, a compatible ART build, Android 17 system
artifacts, or the complete Bionic and service interfaces needed to boot them.
The host reports an error if the engine adapter is unavailable.

The package builder reads PNG and WIC-supported raster icons, plus adaptive
icons composed from raster, solid-color, or simple vector layers. The
vector renderer supports basic filled paths. Gradients, clipping groups,
and theme-dependent drawables may still require a raster icon in the APK or
its density split. WebP decoding depends on the Windows WIC codec.

## Android 17 SDK prebuilts

Use the opt-in CMake preset to download and stage Google's Android 17 x86-64
Google APIs SDK image, revision 8. The archive is about 2.14 GB and extraction
uses additional disk space. Review the Android SDK system image terms before
enabling it. The staged artifacts are for local development.

```powershell
cmake --preset ninja-clang-cl-aosp-debug
cmake --build --preset build-ninja-clang-aosp-debug --target aosp_prebuilts
```

CMake verifies downloads and unpacks the SDK ZIP. A small native Windows
tool reads the GPT and Android logical partition tables. The build then
invokes pinned portable Windows filesystem tools for the system partition
and the ART APEX.
The latter can contain either EROFS or ext4. No installer, Soong build,
Linux environment, or PowerShell script is required by the build.
All Windows presets share `build/winand`. Reconfigure with the desired
preset before switching between Debug, Release, and the Android-enabled build.
Android downloads and staged files live under `build/winand/winandsys`.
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
`WINAND_AOSP_DOWNLOAD_CACHE` to a directory containing the original archives
and tool files. CMake checks cached files against the same pinned hashes.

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

The experimental x86-64 ELF loader can map a self-contained shared object,
apply relative relocations, and call a function using the System V ABI.
The CTest fixture builds its ELF locally without a Linux sysroot. ART still
needs dependency resolution, Android relocation formats and TLS, and an
adapter that binds the guest imports to Bionic and the Windows host.
