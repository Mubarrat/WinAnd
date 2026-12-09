# WinAnd

WinAnd packages Android apps as Windows executables and provides a Windows-native compatibility runtime for Android x86-64 code.

## Very First Screenshot

![Very First Screenshot](docs/images/screenshots/Screenshot%202026-12-09%20082006.png)

## Why WinAnd

Microsoft removed Windows Subsystem for Android (WSA) and the Amazon Appstore
from the Microsoft Store on March 5, 2025. WinAnd is building an independent,
open-source way to bring Android apps to the Windows desktop.
[Microsoft Support](https://support.microsoft.com/en-us/windows/apps/mobileapps/install-mobile-apps-and-the-amazon-appstore-on-windows)

The goal is to package an APK as an EXE, open it from Explorer or the Start menu,
and interact with the app in its own Windows window. WinAndSys runs guest code
inside the Windows process without a separate Android virtual machine. The
packager and launcher already work. Running and interacting with a real Android
Activity is the next milestone. Think of it as Wine for Android on Windows.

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

## Project status

**Breezy Weather now renders its first Activity frame in a Win32 window. Startup still takes many seconds; a native loading window appears while ART and the app initialize.**

| Area | Current result |
| --- | --- |
| Windows launcher | Inspect and package APKs and bundles, select a runtime, and open the Win32 host. |
| Android native code | ELF fixtures cover relocations, dynamic TLS, unwinding, guest GS translation, and inline Linux syscalls. Bionic coverage is partial and includes Windows-backed IPv4 and IPv6 interface enumeration. |
| Stock ART | The packaged Breezy Weather launch resolves the staged ART and framework ELF dependency graphs and starts the Android 17 x86-64 VM in interpreter-only mode. ART JIT remains disabled until runtime-generated code receives the same verified FS/GS/syscall handling as staged ELF code. |
| VM and app launch | Packaged launches read manifest metadata from the PE version resource. Direct `winand app run` launches pass package identity and launcher metadata through the versioned runtime ABI and stage APK bytes. The ART bridge creates the app class loader, `LoadedApk`, and app `ContextImpl`; APK native libraries are prepared and mapped. ART worker-thread linker namespace APIs are routed through the runtime backend. Package data directories are created under the configured data mount, and `ApplicationInfo.dataDir` uses `/data/user/0/<package>`. `realpath()` keeps resolved paths inside their guest mount. DevTools confirms database initialization, AndroidX Startup, and the launcher Activity reaching resume. The software path renders and uploads a Breezy Weather Activity frame. A single full-size app window shows the packaged round icon during ART startup; its first Android frame fades in over the splash. |
| Binder and display | The out-of-process broker supports a tested subset of ServiceManager and Binder transport. A split C++20 AIDL engine uses compile-time service registration and named, layout-checked Binder command definitions for partial typed display, locale, sensor, activity, notification, PackageManager, ActivityClientController, Connectivity, JobScheduler, and SurfaceComposer implementations. SurfaceComposer transfers display-event sockets as correctly typed Binder FD objects; the runtime imports them and receives a `requestNextVsync` transaction. A first software frame is verified, while complete Binder driver semantics, Android service coverage, real WindowManager/InputChannel delivery, direct Android GPU rendering, and Choreographer-driven redraw scheduling remain incomplete. |

See the [ART diagnostics](winand/SUPPORT.md#art-startup-diagnostics) for the staged image, import checks, and DevTools launch setup.

The standard Windows CMake build downloads the current x86-64 AOSP Cuttlefish image from `aosp-android-latest-release` and stages its libraries under `build/winand/winandsys/bin/android`; a local `system.img` can override the download. Raw extraction and verified prepared plans are cached under `%LOCALAPPDATA%/WinAnd/aosp-cache` by default, survive CMake clean, and are shared between Debug and Release (`WINAND_AOSP_CACHE_DIR` changes the location). Staging uses the native C++ preparer to emit packed binary syscall, FS/GS TLS, and BoringCrypto plans before publishing the runtime tree. No Python preparation source or JSON plan intermediary is used. Packed plans are checked against original and translated hashes. Fused `mov eax, imm32; syscall` sites use direct-call bridges; standalone syscall sites retain the `ud2` VEH path. At startup, the runtime selects direct `%fs` execution with WRFSBASE only when CPUID and a Windows thread-switch round-trip both pass; otherwise it binds the offline FS thunks. GS always uses AOT thunks with VEH recovery. BoringCrypto binary plans carry expected hashes for both FS modes. `winand app build` embeds prepared application-native artifacts, and packaged startup loads supported x86-64 ELF libraries before VM startup; Java class-loader integration and application JNI loading remain incomplete. See the [native translation design](docs/design/1-AOT-Translation.md) for the current boundary and remaining work.

Native staging skips AOSP `libc.so`, `libm.so`, and the other libraries routed
through `libbionic-win.dll`, because the ART loader never maps those ELF copies.
Other libraries with unsupported indexed `%fs` instructions still stop
preparation with a diagnostic naming the library and instruction address; a
non-WRFSBASE fallback for those forms remains unimplemented.

ART is currently started with `-Xint`. Removing that option alone is unsafe:
the AOSP x86-64 JIT emits GS-relative accesses, while WinAnd's verified FS/GS
translation currently applies to staged ELF images, not memory generated by
the JIT. Runtime code publication, decoding, and translation for generated
code must be implemented before JIT is enabled. JIT is also not a fix for the
measured cold class-loading delay; it compiles hot methods after execution.


Packed TLS plans reduced translation-plan handling from **179.25 s to 25.89 s** across 296 library loads in a Breezy Weather Debug launch through DevTools. The loader still verifies the source ELF and prepared artifacts. TLS records now use inline fixed-size buffers and linear overlap validation; this change has not yet been measured in a full launch. The versioned `/dev/ashmem<boot_id>` path is recognized, and DevTools captures successful notification channel Binder replies. Android linker namespace calls route through a process-wide backend so ART worker threads can use it. Startup now pre-creates standard package data directories and Bionic maps POSIX byte-range lock calls to Windows file locks. A DevTools CFI abort was traced to a loaded `libhwui.so` without `__cfi_check`; matching AOSP's unchecked-library handling lets startup proceed. AndroidX skips `ProcessLifecycleInitializer` when provider discovery is unavailable and completes four other initializers. DevTools later confirms Activity creation, attachment, and resume. The current software renderer still needs to pass View measurement/layout/drawing and present a frame in the Windows host. See the Binder design for the current service and runtime boundary.

The ART bridge now discovers each ELF dependency graph before mapping. Independent libraries map and relocate in dependency-depth waves on a bounded worker pool; ELF initializers still run sequentially in dependency-first order. The loader emits an `elf.dependency_graph.mapped` event and `WINAND_PROFILE_ELF=1` reports mapping and initializer timings. The first adapter-driven Breezy Weather verification did not complete successfully, so the parallel path's runtime correctness and speedup remain unverified.

## Build and test on Windows

Open an x64 Visual Studio developer prompt with the Windows SDK, clang-cl, Ninja, and CMake 3.24 or newer available.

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
- **Application metadata.** The C++ reader examines Android manifests and resource tables for package identity, labels, versions, and launcher icons. When present, Android's `roundIcon` is preferred for the Windows icon and startup splash; otherwise the regular launcher icon is used. Icons are embedded at 256×256 resolution. Some adaptive or vector icon styles still require raster assets in the package or a density split.
- **Single-file payload.** The builder uses `winand_stub.exe` and writes uncompressed ZIP members, including members of nested split APKs, to a versioned `WINANDEX` section in the PE overlay. Build and install check expansion size, entry count, nesting, compression ratio, and overlapping ZIP member data before writing expanded output. The original packages remain in the `WINANDPK` overlay so existing readers can launch them and their bytes and signatures are preserved. A compatible WinAndSys runtime is still required. Current launchers use the original packages. Direct access to the expanded section is future runtime work.
- **Release CRT packaging.** Release `winand.exe` and `winand_stub.exe` statically link the Microsoft CRT, so each packaged application remains a single EXE without a VC runtime installation. The WinAndSys Release install places `vcruntime140.dll`, `vcruntime140_1.dll`, and `msvcp140.dll` beside its DLLs. Debug CRT DLLs are never installed.
- **Mapped package access.** The launcher can read overlay payloads through a Windows file mapping without unpacking the complete archive at startup. Guest execution may still decompress entries, allocate memory, and write application data. The CLI can also pass packages directly to the runtime through `winand app run` without creating an EXE.
- **Runtime selection.** Register existing WinAndSys folders with `winand runtime add`, inspect them with `runtime list`, and select a preferred folder with `runtime default`. Per-app settings live in `.winand.jsonc` beside the app or in the working directory. Parent configs resolve from the selected file's `parent` chain. `winand app run --config <file>` or a packaged EXE's `--config <file>` selects a valid existing JSONC file instead of automatic discovery. Saving updates only the selected setting in place, preserving existing comments, structure, encoding, and indentation; a new file uses tab indentation. The launcher can also consult the registration store through the CLI or offer a Windows task dialog and folder picker. Distinct EXEs can coexist as files. Independent profiles or concurrent installed versions for one Android package identity are outside the verified workflows.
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
The mmap area and Binder command set are still partial; file descriptors,
complete reference semantics, Android framework services, and full Activity
window lifecycle are not implemented. See the
[NT namespace and Binder design](docs/design/2-nt-namespace-binder.md) for the
supported protocol and remaining gaps.

## Current runtime work

The current Breezy Weather path creates the app context and launcher Activity,
resumes it, and uploads software-rendered frames into the Win32 window. Mouse,
keyboard, and committed IME text are queued to the Android runtime thread and
sent directly to the launcher Activity. ART startup, main-Looper dispatch,
input handling, and software rendering run off the Win32 message thread.
Completed software frames are borrowed until the UI thread uploads or drops
them; the runtime waits for that acknowledgement before rendering into the same
buffer again. D3D still uploads software-rendered pixels, so this removes one
host copy but is not the direct-GPU rendering path.
This is not yet the normal Android window/input pipeline: Android
`InputChannel`/`ViewRootImpl` delivery and invalidation-driven Choreographer
scheduling are incomplete. A 16 ms Win32 timer still requests frames, and
swap-chain upload/presentation remains on the window thread. The search-screen
interaction gate has not been verified.

Remaining work includes moving frame scheduling to Android Choreographer,
implementing Android's input-channel pipeline, validating interactive input
with Breezy Weather, implementing direct GPU presentation, adding a hash-keyed
ART AOT cache, and safely translating JIT-generated code before enabling ART
JIT. See the [roadmap](docs/ROADMAP.md) for current status and limitations.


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
