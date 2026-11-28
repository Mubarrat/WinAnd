# WinAnd

WinAnd is an independent Android application packager and an in-development native Windows compatibility layer. Its goal is to run compiled Android apps in a Windows process without booting a Linux kernel, a Hyper-V guest, or an emulated phone. ART would run Android bytecode inside that process, while the native compatibility layer would load supported Android libraries and bridge their platform calls to Windows.

## Project status

The package builder, launcher, and native Windows host build on x64 Windows. Tests execute x86-64 ELF fixtures through the native host. The main build loads `libart.so` from AOSP CI build 16968706 (Android 17, x86-64) with the Android guest unwinder. The opt-in VM startup probe loads `libartpalette-system.so` and passes the observed x86-64 TLS loads and stack-guard setup. The current probe stalls during x86-64 ART thread setup, which expects a Linux guest GS base. Starting the ART VM and launching a real Android Activity remain open. See the [support matrix](winand/SUPPORT.md#support-matrix) for current verification.

On AOSP CI build 16968706, the `libart.so` and `libsqlite.so` import audits pass. The `libandroidfw.so`, `libopenjdk.so`, and `libhwui.so` audits report 13, 12, and 47 unresolved imports respectively. All eight CTest suites passed in `build/winand`.

If startup reports unresolved ELF symbols, open the **Full report** path near the top of the dialog. It contains the complete list and the libraries that import each symbol. See [ART startup diagnostics](winand/SUPPORT.md#art-startup-diagnostics).

## Packaging and portability

- **Package inputs.** Build and inspect APKs, APK bundles such as APKM, XAPK, and APKS, and Android App Bundles (AAB). You can pass split APKs explicitly with repeatable `--package` options. The packager can preserve a bundle as supplied. Generating device-specific APKs from an AAB and successfully launching every bundle layout are separate capabilities.
- **Application metadata.** The C++ reader examines Android manifests and resource tables for package identity, labels, versions, and launcher icons. The builder writes available metadata to `RT_VERSION` and supported icons to `RT_ICON` and `RT_GROUP_ICON`. Some adaptive or vector icon styles still require raster assets in the package or a density split.
- **Single-file payload.** The builder uses `winand_stub.exe` and writes uncompressed ZIP members, including members of nested split APKs, to a versioned `WINANDEX` section in the PE overlay. Build and install check expansion size, entry count, nesting, compression ratio, and overlapping ZIP member data before writing expanded output. The original packages remain in the `WINANDPK` overlay so existing readers can launch them and their bytes and signatures are preserved. A compatible WinAndSys runtime is still required. Current launchers use the original packages. Direct access to the expanded section is future runtime work.
- **Mapped package access.** The launcher can read overlay payloads through a Windows file mapping without unpacking the complete archive at startup. Guest execution may still decompress entries, allocate memory, and write application data. The CLI can also pass packages directly to the runtime through `winand app run` without creating an EXE.
- **Runtime selection.** Register existing WinAndSys folders with `winand runtime add`, inspect them with `runtime list`, and select a preferred folder with `runtime default`. The launcher can read per-app `.winand.jsonc` and generated `.winand-generated.json` files, consult the registration store through the CLI, or offer a Windows task dialog and folder picker. Distinct EXEs can coexist as files. Independent profiles or concurrent installed versions for one Android package identity are outside the verified workflows.
- **Windows registration.** Building or copying an EXE requires no app registration. The optional `app install` command creates normal Windows integration, including Start menu and Installed apps entries and supported file associations. Runtime discovery uses file-based configuration. Installing a package is distinct from registering a WinAndSys folder.

For a trusted package that exceeds the ZIP-bomb thresholds, pass `--no-scan` to `winand app build` or `winand app install`. Both modes check available space on the output drive for the staged EXE, including the original packages and expanded entries. Malformed archives still fail to build.

## Native runtime architecture

| Component | Current role and limits |
| --- | --- |
| `winand_runtime.dll` | Exposes `WinAndLaunchV1`, creates a Win32 window and DirectComposition swapchain, and supplies a Windows message loop and normalized mouse and keyboard input. ANGLE, Vulkan, and app-specific Windows desktop integrations are future work. |
| `libbionic-win.dll` and ELF loading | Provides part of Android's libc, libm, and libdl interfaces. Tests cover linked ELF images, SysV imports and variadic calls, GNU and SysV hash tables, Android relocations, cross-library dynamic TLS, and guest access-violation recovery. Guests can discover DWARF unwind metadata through `dl_iterate_phdr` and use the optional Android guest unwinder. Guest `%gs` and full signal delivery remain open. |
| `winand_framework.dll` and `winand_art_bridge.dll` | Define and implement the experimental engine handoff. The ART bridge prefers `bin/android/libart.so` and falls back to the staged ART APEX. It audits strong ELF imports before running constructors. Booting the VM with `JNI_CreateJavaVM` and hosting the Android Activity lifecycle remain open. |
| AOSP runtime artifacts | The optional Android-enabled preset stages framework and ART files from an x86-64 non-GMS image from AOSP CI or a local AOSP build. The staged libraries need a compatible loader, native dependencies, and matching boot artifacts. |

The project uses C++20 alongside C and x64-specific code, with CMake, Ninja, and clang-cl for Windows builds. The shared code supports JSON and JSONC with BOM-aware text decoding. The CLI's global `--json` mode emits a structured result and avoids interactive runtime prompts.

## Development roadmap

1. **Packaging and release verification.** Extend bundle and split-package coverage. Verify overlay compatibility, signing and stub updates, and Windows installation on clean systems. `app update` replaces a packaged app's stub. An archive-based updater for WinAnd itself is a separate proposal.
2. **Native Android library execution.** Extend ELF dependency resolution, Android relocations, TLS, unwind support, and the Bionic APIs needed by real NDK libraries. Validate the System V to Windows x64 boundary with native tests. Specific page layouts and boundary timings need implementation and measurement.
3. **ART and the Android framework.** Prioritize the imports and runtime behavior needed to boot ART with matching Android 17 artifacts and execute a small DEX method. Then launch a small offline APK and verify its Activity lifecycle, resources, package and window APIs, input, and rendering. Compatibility with stock framework JARs and precompiled boot images needs testing.
4. **Windows graphics, media, and app integration.** Explore ANGLE or Vulkan presentation, WebView2, Media Foundation and WASAPI, and Android IPC and app services over Windows primitives such as named pipes. Per-app desktop controls, Android Studio debugging, and WinGet distribution are proposed work.

## Project scope

WinAnd packages existing Android binaries for local Windows use. Android packages keep their compiled code and remain in Android formats inside the EXE. The project does not transpile Android source into a Windows app or produce a replacement artifact for Google Play. The runtime design implements the Android APIs apps need on Windows, with phone hardware stacks and a full Android system environment outside its scope. Google Play Store, Google Mobile Services, and microG compatibility are unverified.

Use `winand runtime default --clear` to clear the preferred runtime while
keeping registered folders.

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
winand app install example.apk
winand app list
winand runtime list --json
winand doctor --json
```

- **Build** embeds the input package bytes in an executable based on `winand_stub.exe`. Windows metadata and the icon are derived from the package when the relevant resources are available.
- **Install** builds an executable and registers it with Windows. Installation is per-user by default. Use an elevated prompt and `--system` for a system-wide installation.
- **Run** launches a package directly through WinAndSys. Use `--runtime <name>` or `--winandsys <directory>` to select the runtime explicitly. Arguments after the first literal `--` are forwarded to the app.
- **Inspect** reads package or executable metadata. Use `--json` for structured output from the CLI.

Guest code uses the Windows permissions of the launching process. Use external isolation if you need a separate trust boundary. See the [security policy](SECURITY.md) for the security model and reporting instructions.

## Repository layout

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

For general project questions, email [contact@mubarrat.com](mailto:contact@mubarrat.com).

WinAnd is an independent open-source compatibility layer and does not redistribute proprietary Google or third-party application binaries. All trademarks belong to their respective owners.

If you have any copyright, trademark, or licensing concerns regarding anything in this repository, please contact contact@mubarrat.com directly and we will promptly review and address it.
