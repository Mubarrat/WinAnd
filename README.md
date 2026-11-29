# WinAnd

WinAnd is an independent Android application packager and an in-development native Windows compatibility layer. Its goal is to run compiled Android apps in a Windows process without booting a Linux kernel, a Hyper-V guest, or an emulated phone.

ART would run Android bytecode inside that process, while the native compatibility layer would load supported Android libraries and bridge their platform calls to Windows.

WinAnd is designed as a Windows-native compatibility runtime rather than a conventional Android emulator. Instead of virtualizing an entire Android device, it aims to implement the Android runtime interfaces and operating-system behavior required by applications, using Windows facilities underneath.

The long-term goal is to provide an integrated Android application environment on Windows, including application management, native desktop integration, configurable runtime environments, and developer-oriented diagnostic tools.

## Project status

**Packaging and the native Windows host work. Android VM startup and real Activity launch remain unverified.**

The current runtime baseline is AOSP CI build 16968706 (Android 17, x86-64). The experimental ART probe reached native library preload with cached guest GS and inline syscall translation enabled. All nine main-build CTest suites passed.

The staged ART investigation has progressed beyond initial ELF loading and library initialization. Guest GS translation is being exercised during the experimental ART startup path. The probe also includes inline syscall translation planning for the staged sanitizer runtime. These are experimental execution paths, not evidence of a completed Android VM boot.

| Staged library | Unresolved ELF imports |
| --- | --- |
| `libart.so` | 0 |
| `libandroid.so` and `libandroid_runtime.so` | The same 25 symbols across their dependency graphs |

The unresolved-import count is an ELF dependency audit result. It does not establish that every imported function's behavior is implemented or that the libraries can complete initialization.

See the [ART startup diagnostics](winand/SUPPORT.md#art-startup-diagnostics) for the audit and probe setup.

### Current milestones

| Area | Status |
| --- | --- |
| Windows host and CLI | Implemented |
| Package inspection and executable packaging | Implemented |
| Runtime discovery and selection | Implemented |
| Native Windows window and input infrastructure | Implemented |
| Bionic compatibility | Partial implementation, with tests |
| ELF loading and Android relocations | Substantial implementation, with tests |
| Cross-library dynamic TLS | Implemented for tested cases |
| Guest unwinder | Implemented and tested |
| ART ELF loading and initializers | Demonstrated |
| Guest GS translation | Experimental ART probe |
| Inline syscall translation | Experimental ART probe |
| ART JIT-generated GS handling | Unverified |
| Complete ART VM boot | Unverified |
| `JNI_CreateJavaVM` success | Unverified |
| DEX execution | Unverified |
| Android Activity lifecycle | Unverified |
| Real Android Activity launch | Unverified |
| Complete Android graphics and media integration | Future work |

## Architecture and project separation

WinAnd deliberately separates the Windows-facing application from the Android system runtime.

| Project | Responsibility |
| --- | --- |
| **WinAnd** | Windows application, CLI, packaging, installation, runtime management, configuration, launcher, and desktop integration |
| **WinAndSys** | Android runtime components, Bionic compatibility, ART integration, framework support, and native system interfaces |

They are separate top-level projects within the repository and are intended to evolve and be versioned independently.

This separation provides several benefits:

- WinAnd can evolve its Windows-facing functionality without requiring every Android runtime component to change.
- WinAndSys can evolve alongside Android platform versions.
- Multiple compatible WinAndSys folders can coexist.
- Runtime selection is explicit and can be configured independently of application packaging.
- The Windows application does not need to contain every Android implementation detail.

The intended interface between WinAnd and WinAndSys is a stable, versioned boundary. Future changes should preserve compatibility through explicit ABI versioning, capability negotiation, and well-defined ownership and error semantics.

### Configuration philosophy

WinAnd follows the principle:

**WinAnd is honest by default.**

Runtime selection and application configuration should be understandable and explicit. The application should not silently pretend that a particular runtime or application-specific configuration exists when it has not been configured.

The configuration model distinguishes user-owned configuration from machine-generated settings:

| File | Purpose |
| --- | --- |
| `.winand.jsonc` | User-owned, editable JSONC configuration |
| `.winand-generated.json` | Machine-generated configuration |

Runtime selection can also be influenced by command-line arguments, working-directory configuration, executable-adjacent configuration, and registered runtime folders.

The design aims to minimize hidden mutable configuration while retaining the persistent state required for runtime registration, application data, and normal execution.

### Runtime versioning

WinAnd and WinAndSys have different versioning responsibilities.

- WinAnd versions represent the Windows-facing application, CLI, packaging, and management interfaces.
- WinAndSys versions represent the Android system runtime and its compatibility generation.
- A compatible WinAndSys version should be selected rather than blindly choosing the newest registered folder.
- Multiple compatible runtime folders can coexist.

The intention is to let the Windows application and Android system runtime evolve without forcing every release to share one version number.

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
- **Runtime default** selects a preferred WinAndSys folder. Use `winand runtime default --clear` to clear the selection while keeping registered folders.
- **Inspect** reads package or executable metadata. Use `--json` for structured output from the CLI.

The CLI is intended to remain a first-class interface even when a graphical management application becomes available. The future GUI is intended to build on the same underlying command and runtime infrastructure rather than maintain a separate implementation of runtime management.

Guest code uses the Windows permissions of the launching process. Use external isolation if you need a separate trust boundary. See the [security policy](SECURITY.md) for the security model and reporting instructions.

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
| `libbionic-win.dll` and ELF loading | Provides part of Android's libc, libm, and libdl interfaces. Tests cover linked ELF images, SysV imports and variadic calls, GNU and SysV hash tables, Android relocations, cross-library dynamic TLS, and guest access-violation recovery. Guests can discover DWARF unwind metadata through `dl_iterate_phdr` and use the optional Android guest unwinder. The opt-in probe translates the staged ART ELF guest GS accesses. ART JIT output and full signal delivery remain open. |
| `winand_framework.dll` and `winand_art_bridge.dll` | Define and implement the experimental engine handoff. The ART bridge prefers `bin/android/libart.so` and falls back to the staged ART APEX. It audits strong ELF imports before running constructors. Booting the VM with `JNI_CreateJavaVM` and hosting the Android Activity lifecycle remain open. |
| AOSP runtime artifacts | The optional Android-enabled preset stages framework and ART files from an x86-64 non-GMS image from AOSP CI or a local AOSP build. The staged libraries need a compatible loader, native dependencies, and matching boot artifacts. |

The project uses C++20 alongside C and x64-specific code, with CMake, Ninja, and clang-cl for Windows builds. The shared code supports JSON and JSONC with BOM-aware text decoding. The CLI's global `--json` mode emits a structured result and avoids interactive runtime prompts.

### ELF loading and native compatibility

Android x86-64 native libraries use the System V AMD64 ABI, while Windows x64 uses the Microsoft x64 ABI.

WinAnd therefore needs to handle the differences between the guest and host execution environments, including:

- Calling conventions and register usage.
- ELF loading and relocation.
- Symbol resolution.
- Thread-local storage.
- Stack and exception unwinding.
- Memory protection and executable mappings.
- Linux-compatible descriptor and system interfaces.
- Guest-to-host transitions.

The ELF implementation includes Android relocation handling, GNU and SysV hash support, dynamic symbol resolution, and cross-library dynamic TLS for tested cases.

The guest unwinder supports DWARF CFI, LSDA, and the Itanium C++ ABI. The optional Android guest unwinder allows native guest code to discover relevant unwind metadata through the ELF loader.

These mechanisms are necessary foundations for executing real Android native libraries. They do not imply complete compatibility with every NDK library or Android platform dependency.

### Bionic compatibility

`libbionic-win.dll` implements a subset of Android's Bionic interfaces using Windows-backed functionality.

Implemented and tested areas include selected:

- libc functions.
- libm functions.
- libdl functionality.
- File and descriptor operations.
- Memory and string operations.
- Threading and synchronization.
- Thread-specific data.
- Filesystem compatibility.
- Resource limits and system information.
- Time parsing and file notifications.
- Extended attributes.
- ELF-related interfaces.

The implementation aims to preserve Android/Linux API semantics rather than merely satisfy symbol lookup.

A native library can have all of its ELF imports resolved and still require behavior that has not yet been implemented. Missing APIs, unsupported flags, differences in blocking behavior, and platform-specific assumptions can still prevent successful execution.

### Guest TLS and GS translation

Linux x86-64 and Windows x64 use segment registers differently.

Windows x64 uses GS for its Thread Environment Block, while ART's Linux x86-64 execution path expects guest thread-related data through GS.

WinAnd has introduced offline analysis and translation planning for guest GS accesses in staged ELF libraries.

The development process includes:

1. Decoding guest GS instruction sites.
2. Verifying instruction bytes against the ELF image.
3. Recording translation sites in a cached plan.
4. Applying translated execution paths through the ELF loader.
5. Testing translated instruction execution and preservation of the Windows TEB.

A translated fixture has demonstrated a guest GS load through a thunk, with execution resuming after the original instruction and the Windows TEB remaining intact.

The experimental ART probe has progressed beyond the original GS thread-setup blocker.

JIT-generated code is a separate challenge because instructions generated after ELF loading are not automatically covered by offline translation. Complete ART thread lifecycle and JIT compatibility remain unverified.

### Raw Linux syscall translation

Android native code can issue Linux syscalls directly instead of calling a Bionic wrapper.

Such instructions must not accidentally execute using the Windows host syscall interface. Guest syscall execution needs to reach a WinAnd-controlled Linux-compatible dispatcher.

The ART translation infrastructure has been extended to represent both GS and syscall instruction sites:

```cpp
struct TranslationSites {
	std::vector<uint64_t> gs;
	std::vector<uint64_t> syscalls;
};
```

The translation-plan reader supports version 4 plans containing inline syscall records. The ART bridge can select a separate translation plan for the staged x86-64 Android UBSan runtime:

`libclang_rt.ubsan_standalone-x86_64-android.so`

The loader receives both GS and syscall translation sites.

This is experimental infrastructure. Enabling translation plans does not establish that every guest syscall instruction is intercepted, that every syscall reaches the dispatcher, or that the required Linux syscall semantics are complete.

The intended execution boundary is:

```text
Android native code
	|
	+-- Bionic API
	|	|
	|	+-- WinAnd Bionic implementation
	|		|
	|		+-- Windows APIs
	|
	+-- Raw Linux syscall
		|
		+-- Guest syscall translation/interception
			|
			+-- WinAnd Linux-compatible dispatcher
				|
				+-- Windows APIs
```

Both paths must be handled. A raw guest syscall must never be interpreted as an unrelated Windows host syscall.

### ART and Android framework integration

The current ART baseline is an Android 17 x86-64 AOSP CI build.

The experimental bridge:

- Locates staged ART libraries.
- Audits strong ELF imports.
- Loads dependencies.
- Executes library initializers.
- Supports optional guest unwinding.
- Uses cached guest GS translation plans.
- Supports inline syscall translation plans in the experimental loading path.

The current probe has reached native library preload. Complete VM initialization through `JNI_CreateJavaVM` has not been demonstrated.

After ART boot, additional work is required to execute DEX code, initialize the Android framework, create application processes, and host Activity lifecycle operations.

## Windows-backed virtual filesystem

WinAnd provides a guest filesystem abstraction over Windows storage.

The design maps Android-style paths to Windows-backed storage roots.

| Guest root | Intended role |
| --- | --- |
| `/sdcard` | Shared user storage |
| `/data` | Android data filesystem |
| `/system` | WinAndSys system files |
| `/tmp` | Temporary guest storage |

Path aliases include:

| Android path | Guest root |
| --- | --- |
| `/storage/emulated/0` | `/sdcard` |
| `/data/data` | `/data` |
| `/data/user/0` | `/data` |
| `/apex` | `/system/apex` |
| `/data/local/tmp` | `/tmp` |

The filesystem layer also handles relative paths, dot segments, mount boundaries, Windows path conversion, and virtual `/proc` paths.

The implementation aims to expose Android-compatible filesystem behavior without requiring a Linux filesystem to be mounted on Windows.

The Windows account running the application remains the ultimate authority for host filesystem access. Android-style permissions do not create an independent Windows security boundary.

## Development roadmap

1. **Packaging and release verification.** Extend bundle and split-package coverage. Verify overlay compatibility, signing and stub updates, and Windows installation on clean systems. `app update` replaces a packaged app's stub. An archive-based updater for WinAnd itself is a separate proposal.

2. **Native Android library execution.** Extend ELF dependency resolution, Android relocations, TLS, unwind support, and the Bionic APIs needed by real NDK libraries. Validate the System V to Windows x64 boundary with native tests. Specific page layouts and boundary timings need implementation and measurement.

3. **ART and the Android framework.** Prioritize the imports and runtime behavior needed to boot ART with matching Android 17 artifacts and execute a small DEX method. Then launch a small offline APK and verify its Activity lifecycle, resources, package and window APIs, input, and rendering. Compatibility with stock framework JARs and precompiled boot images needs testing.

4. **Windows graphics, media, and app integration.** Explore ANGLE or Vulkan presentation, WebView2, Media Foundation and WASAPI, and Android IPC and app services over Windows primitives such as named pipes. Per-app desktop controls, Android Studio debugging, and WinGet distribution are proposed work.

## Future Windows desktop integration

WinAnd is intended to provide more than a Windows window containing an Android application. Its long-term desktop integration goal is to make Android applications behave naturally within the Windows environment while retaining their Android application semantics.

The runtime should translate Android application behavior into appropriate Windows interactions rather than introducing unnecessary artificial behavior associated with traditional virtual machines.

### Native application windows

Android applications are intended to appear in independent Windows-native windows.

The windowing experience should integrate with standard Windows conventions, including:

- Native Windows caption and window frame.
- Minimize, maximize, restore, move, resize, and close.
- Standard Windows system-menu operations.
- Application-specific window actions.
- Window activation and focus management.
- Native desktop window behavior.
- Application-specific information and controls.

The intended system menu could combine ordinary Windows window operations with Android-specific actions.

For example, clicking an application's window icon could expose:

- Application information.
- Application-specific settings.
- Input binding.
- Screenshot capture.
- Window management.
- Application restart or termination.

The design should use native Windows window-management behavior wherever practical instead of unnecessarily recreating standard desktop functionality.

### Input handling and device semantics

WinAnd aims to provide direct and predictable input handling.

Input should preserve the semantics of the physical device rather than converting every interaction into a simulated touchscreen event.

| Physical input | Intended Android-side behavior |
| --- | --- |
| Mouse click | Mouse interaction |
| Mouse drag | Immediate pointer dragging |
| Mouse right-click | Context-menu or application-specific mouse action |
| Mouse wheel | Scroll interaction |
| Keyboard | Keyboard input with text composition |
| Touchscreen | Native touch and multitouch events |
| Controller | Configurable controller bindings |

The intended mouse behavior includes:

- Immediate dragging without artificial hold delays.
- Native-style text selection.
- Context-menu interaction.
- Smooth scrolling.
- Drag-and-drop where supported.
- Appropriate mouse-button semantics.

Touchscreen input should retain Android touch behavior, including taps, swipes, pinch gestures, and multitouch interactions.

Keyboard integration should account for Windows text input and IME composition rather than relying only on raw key codes. This includes translating composed text and candidate-selection behavior into Android-compatible input operations.

The goal is to avoid the input latency and unnatural device simulation that can occur when a runtime treats every Windows input device as a touchscreen.

### Advanced input binding

A dedicated input-binding system is planned for mapping keyboard and controller inputs to Android application controls.

Unlike conventional coordinate-only mapping, WinAnd is intended to support several targeting strategies.

| Targeting method | Description |
| --- | --- |
| Coordinate-based | Bind an input to a screen coordinate |
| Layout-based | Resolve a target relative to an application layout |
| Accessibility-node-based | Identify a control through its accessibility representation |
| Android-native-node-based | Identify a native Android view or node directly |

Coordinate-based bindings are useful for applications without accessible semantic information. Layout-based bindings can adapt to different window dimensions. Accessibility and Android-native node targeting can provide more stable semantic references when those nodes are exposed.

Accessibility-node-based and Android-native-node-based targeting are preferred where practical because they can avoid many of the problems associated with fixed coordinates.

A binding should resolve its target against the current application hierarchy rather than assuming that a previously observed node remains valid indefinitely. If a target disappears or becomes detached, WinAnd should report the unresolved binding instead of silently activating an unrelated control.

Bindings are intended to be editable and persistent.

Changes should be saved immediately to the machine-generated `.winand-generated.json` configuration, without requiring the user to manually edit configuration files.

The long-term goal is to make input binding work across different resolutions, window sizes, and application layouts while retaining explicit control over how each binding is resolved.

### Windows file associations and URI integration

WinAnd is intended to integrate Android applications with the Windows shell.

Potential integrations include:

- Opening Android-supported files through registered Windows associations.
- Registering supported URI schemes.
- Routing incoming URI requests to Android applications.
- Passing selected files into Android applications.
- Translating selected Android application identities to Windows applications.
- Supporting application-specific file and protocol registration.

For example, an Android application registered to handle a particular URI scheme could eventually receive matching Windows-originated URI requests.

Android `ACTION_VIEW` requests for HTTPS resources could also be routed to the Windows default browser where the requested behavior is compatible.

This requires intent-aware routing rather than assuming every Android intent has a direct Windows equivalent.

Package translation should distinguish application-launch substitution from intent-level translation. Replacing an Android package launch with a Windows application does not automatically reproduce every Android intent, permission, or callback.

### Windows-native file dialogs

WinAnd is intended to bridge Android file-selection workflows to Windows-native file dialogs.

Potential integrations include:

- File opening.
- File saving.
- Folder selection.
- Multiple-file selection.
- Drag-and-drop.
- Windows shell integration.

Android applications commonly use the Storage Access Framework rather than receiving arbitrary host filesystem paths.

Consequently, a Windows file selection must eventually be represented through appropriate Android-compatible document URIs, permissions, streams, or file descriptors.

Returning a Windows path alone would not provide full Storage Access Framework compatibility.

### Windows-backed storage

The guest filesystem is intended to provide Android-style storage paths over Windows-backed storage.

The longer-term goal includes:

- Shared internal storage.
- Application-private data.
- Application-specific cache.
- Temporary storage.
- Android system files.
- Windows-backed capacity reporting.
- Appropriate guest filesystem permissions.
- Native Windows filesystem integration.

Application data should remain separate from ordinary shared storage, and the runtime should preserve the distinction between application-private data and user-accessible files.

The filesystem abstraction should make Windows storage available through Android-compatible interfaces without pretending that Windows permissions provide Android-style application isolation.

## Future Android application diagnostics and Developer Tools

A major long-term ambition is to make WinAnd a useful development and inspection environment, not merely an application launcher.

WinAnd Developer Tools is intended to expose the internal behavior of applications running through WinAnd.

The idea is to provide visibility across the Android application, ART, Android framework, native ELF libraries, Bionic, and the Windows compatibility layer.

This would allow developers to inspect an application's execution without treating the Android runtime as an opaque black box.

### Application and process inspection

Potential capabilities include:

- Running application identification.
- Application package information.
- Process and thread inspection.
- Loaded native libraries.
- Runtime configuration.
- Android system properties.
- Application logs.
- Application lifecycle information.
- Runtime errors and diagnostics.
- Memory and resource information.
- Native and managed execution state.

The tooling should make it possible to understand which application is running, which runtime it uses, which libraries it has loaded, and where execution is currently taking place.

### Filesystem and application-data inspector

A filesystem inspector is intended to expose application-visible storage.

Potential inspection areas include:

- Application-private files.
- Shared preferences.
- SQLite databases.
- Cache directories.
- External application storage.
- Shared storage.
- Temporary files.
- Android system files.
- Filesystem metadata.
- File-access diagnostics.

Developers should be able to navigate application data and inspect relevant files without manually searching through the Windows backing directories.

Database inspection could provide structured views of SQLite databases rather than exposing only raw files.

Sensitive information, such as credentials, tokens, and private application data, should require appropriate authorization and explicit developer access.

### Network inspector

A network inspector is intended to provide visibility into application networking.

Potential features include:

- Active connections.
- Connection endpoints.
- DNS activity.
- Request and response metadata.
- Transfer sizes.
- Connection timing.
- Network errors.
- Application-associated network activity.
- Runtime-level network diagnostics.

Where application-level instrumentation is available and authorized, the tooling could also inspect request and response information.

However, merely observing Windows network connections does not reveal all application-level information. TLS-encrypted payloads, remote service state, and data stored only in remote cloud accounts require additional authorized access or application-level integration.

For example, local application backup artifacts and an actual remote Google Drive backup are different things. A local filesystem inspector cannot automatically reveal the contents of a remote backup.

### Android element-tree inspector

The Developer Tools are intended to expose the Android application's UI hierarchy.

Potential views include:

- Android view hierarchy.
- Element relationships.
- View identifiers.
- Text and content descriptions.
- Bounds and dimensions.
- Visibility.
- Enabled and selected state.
- Accessibility information.
- Native Android node information.

The accessibility tree and Android-native view hierarchy are related but distinct.

A developer should be able to inspect both where available, understand how elements relate to one another, and identify the actual nodes used by input bindings.

This functionality would also support debugging of layout-dependent and accessibility-dependent input bindings.

### Accessibility and Android-native node inspection

The accessibility inspector is intended to expose the semantic representation of interactive controls.

Potential information includes:

- Accessibility node identity.
- Content descriptions.
- Accessible text.
- Role and class information.
- Parent-child relationships.
- Bounds.
- Available actions.
- Focus state.
- Clickability.
- Accessibility properties.

A separate Android-native node inspector could expose additional native view and node information that is not necessarily represented by the accessibility tree.

The two inspectors would provide complementary views of the application UI.

This is particularly useful for input binding, UI automation, and understanding application accessibility behavior.

### Managed code inspection

Android applications commonly contain DEX bytecode executed by ART.

Developer Tools are intended to provide a way to inspect managed code.

Potential features include:

- DEX file inspection.
- Class and method browsing.
- Method signatures.
- Field information.
- JNI declarations.
- Java-like decompilation.
- Managed execution information.
- ART method metadata.
- Relevant runtime diagnostics.

Java-like decompilation would reconstruct readable representations from DEX bytecode. It would not necessarily reproduce the original source code, comments, local variable names, or original formatting.

Obfuscation and compiler transformations can further limit source reconstruction.

### Native code inspection and disassembly

Native Android libraries are ELF shared objects containing machine code.

Developer Tools are intended to provide native inspection capabilities, including:

- ELF module browsing.
- Exported and imported symbols.
- Symbol information.
- Relocations.
- Native function inspection.
- Assembly disassembly.
- Address navigation.
- Call relationships where available.
- Native execution diagnostics.

The disassembly view should allow developers to inspect the actual native machine instructions rather than relying only on reconstructed high-level source.

Where symbols and debug information exist, the inspector can provide more meaningful function names and source mappings.

### Cross-layer code navigation

One of the most ambitious Developer Tools features is unified navigation between managed and native execution.

An Android application can begin in Java or Kotlin, enter JNI, execute native code, call Bionic, and eventually reach a Windows API through WinAnd.

The intended inspection experience could follow this chain:

```text
DEX method
	|
	+-- ART managed execution
		|
		+-- JNI transition
			|
			+-- Native ELF function
				|
				+-- Bionic function
					|
					+-- WinAnd compatibility implementation
						|
						+-- Windows API
```

This would allow a developer to move between different representations of the same execution path.

For example, a developer could inspect a DEX method, follow its JNI call, inspect the native implementation, examine its Bionic calls, and then inspect the corresponding Windows compatibility operation.

The objective is to make the entire execution pipeline understandable rather than exposing only isolated Android or Windows-level information.

### Interactive execution and development console

Developer Tools are also intended to provide an interactive development environment.

Potential execution environments include:

- Java and ART execution.
- Native Android ELF functions.
- C and C++ code compiled for a supported guest environment.
- Assembly-level inspection and execution.
- JavaScript where an appropriate runtime is available.

These environments would operate within explicitly selected execution contexts.

Native execution must respect the authority of the target process. It should not silently execute arbitrary code or imply that a separate diagnostic interface creates an independent security boundary.

The intended purpose is application development, runtime investigation, compatibility testing, and controlled diagnostics.

### Developer Tools architecture

The Developer Tools UI is intended to be separate from the Android application's execution process.

A possible architecture is:

```mermaid
flowchart TB
	subgraph APP["Android application process"]
		A["Android application"]
		B["ART / Android framework"]
		C["Bionic"]
		D["Runtime instrumentation"]
		A --> B --> C --> D
	end

	subgraph HOST["WinAnd host"]
		E["Diagnostic service"]
		F["Event collection"]
		G["Runtime inspection interface"]
		E --> F --> G
	end

	subgraph DEVTOOLS["WinAnd Developer Tools process"]
		H["Developer Tools UI"]
		I["Diagnostic client"]
		H --> I
	end

	D -->|"Diagnostic events"| E
	I <-->|"IPC / diagnostic ABI"| G
```

The runtime-facing diagnostic interface should be stable and independent of the UI implementation.

A possible implementation direction is:

| Layer | Potential technology |
| --- | --- |
| Runtime and instrumentation | C++ |
| Diagnostic interface | Stable C ABI |
| Communication | IPC |
| Managed/native bridge | C++/CLI |
| User interface | WPF with MVVM |

This keeps .NET outside the Android application's normal execution path.

The architecture should also support selective instrumentation so that diagnostic features do not impose unnecessary overhead when they are not being used.

Potential optimization techniques include buffered asynchronous events, compact records, selective tracing, sampling, and on-demand disassembly.

The actual performance impact of each diagnostic feature must be measured rather than assumed to be negligible.

## Future WinAnd Task Manager

A dedicated WinAnd Task Manager is another long-term ambition.

It would provide a Windows-native management interface for applications and processes running through WinAnd.

The Task Manager and Developer Tools would have different responsibilities.

| Component | Main responsibility |
| --- | --- |
| WinAnd Task Manager | Process management and resource monitoring |
| WinAnd Developer Tools | Application internals, debugging, and diagnostics |

Potential Task Manager capabilities include:

- Listing running Android applications.
- Viewing application process information.
- Inspecting threads.
- Viewing loaded native modules.
- Monitoring memory usage.
- Monitoring CPU utilization.
- Inspecting application lifecycle state.
- Terminating applications.
- Restarting applications.
- Displaying runtime information.
- Identifying the WinAndSys environment used by each process.

The interface should expose Android application information while retaining the conventions of a native Windows management application.

This is a later-stage project and depends on the runtime providing reliable process and resource information.

## Future Android framework and application services

Completing ART initialization is only one part of Android compatibility.

Applications also depend on Android framework APIs and services.

After a successful VM boot, WinAnd needs to progressively implement the framework functionality required by real applications.

Potential areas include:

- Application and Activity lifecycle.
- Application context.
- Package management.
- Resource access.
- Android message loops.
- Handler and Looper behavior.
- Binder-related interfaces.
- Content providers.
- Application services.
- Notifications.
- Permissions.
- Storage Access Framework.
- Android IPC.
- Window and display APIs.
- Input and event dispatch.

The implementation should be driven by actual application requirements and compatibility tests rather than assuming that loading ART alone provides a usable Android environment.

A small offline application is an appropriate early target because it can exercise the framework and Activity lifecycle without immediately depending on remote services or Google Play.

## Future graphics and media integration

The current Windows runtime provides Win32 window and DirectComposition infrastructure.

Full Android graphics and media compatibility requires additional work.

Potential graphics backends include:

- ANGLE.
- Vulkan.
- Windows graphics APIs.
- DirectComposition presentation.

The objective is to translate Android rendering requirements into suitable Windows graphics operations while preserving the expected Android application behavior.

Media integration may use Windows-native facilities such as:

- Media Foundation.
- WASAPI.
- Windows audio devices.
- Windows media decoding and encoding capabilities.

These APIs are potential implementation backends, not replacements for the Android-facing APIs themselves. WinAnd would still need to implement the required Android behavior and lifecycle semantics.

## Future application identity and desktop integration

WinAnd is intended to support configurable translation between selected Android package identities and Windows applications.

For example, an Android application might request that a URL be opened through a browser. Depending on the configured policy, WinAnd could route that operation to the Windows default browser instead of launching a separate Android browser.

This should be implemented as an explicit compatibility and integration policy.

Potential areas include:

- Android package-to-Windows application mappings.
- URI scheme routing.
- Intent-level translation.
- Default application integration.
- File associations.
- Application-specific desktop behavior.

Package-level substitution and intent-level translation must remain distinct because they have different semantics.

A Windows application that replaces an Android package launch does not automatically implement every Android API, intent, permission, or result callback.

## Future compatibility profiles and device configuration

Android applications sometimes depend on device properties, platform configuration, hardware capabilities, or system-reported environment information.

WinAnd is intended to support configurable runtime profiles for compatibility testing and application-specific behavior.

Potential configuration areas include:

- Android API level.
- Device model and manufacturer properties.
- Supported ABI information.
- Display characteristics.
- System properties.
- Runtime feature availability.
- Selected hardware capabilities.
- Application-specific compatibility overrides.

Related properties should remain internally consistent. For example, reported device characteristics should agree with the capabilities actually implemented by the runtime.

Profiles should be intended for legitimate compatibility testing and application behavior configuration. WinAnd cannot guarantee that a Windows execution environment is indistinguishable from a physical Android device because the host operating system, hardware, timing, graphics, sensors, and platform services differ.

## Long-term development direction

The development strategy is to establish a working execution path first, then expand compatibility based on real applications and observable failures.

The intended progression is:

1. Complete the experimental ART startup path.
2. Demonstrate successful `JNI_CreateJavaVM`.
3. Execute a small DEX method.
4. Initialize the required Android framework components.
5. Create an application process.
6. Launch a simple offline APK.
7. Verify Activity lifecycle behavior.
8. Display the Activity in a native Windows window.
9. Verify mouse, keyboard, and touch input.
10. Expand graphics, storage, networking, and service compatibility.
11. Validate multiple unrelated Android applications.
12. Expand Bionic and framework compatibility based on observed requirements.
13. Develop the Windows desktop management and developer-tooling ecosystem.

The first successful ART VM boot is a major runtime milestone. The first visible Android Activity is a separate and equally important integration milestone.

Neither milestone implies universal Android compatibility. Compatibility must be established through progressively broader application testing.

The long-term ambition is to make WinAnd a Windows-native Android compatibility ecosystem with application packaging, runtime management, native desktop integration, configurable environments, application diagnostics, and advanced developer tooling.

## Project scope

WinAnd packages existing Android binaries for local Windows use. Android packages keep their compiled code and remain in Android formats inside the EXE.

The project does not transpile Android source into a Windows app or produce a replacement artifact for Google Play.

The runtime design implements the Android APIs apps need on Windows, with phone hardware stacks and a full Android system environment outside its scope.

Google Play Store, Google Mobile Services, and microG compatibility are unverified.

WinAnd does not currently claim compatibility with arbitrary Android applications. Compatibility depends on the Android APIs, native libraries, framework services, and platform behavior required by each application.

## Security model

WinAnd uses the Windows permissions of the account that launches the application.

Android applications do not automatically receive independent Windows security identities or Android-style isolation boundaries.

Android permission checks and guest identity compatibility are not substitutes for Windows security isolation.

Use external isolation when a separate trust boundary is required.

See [SECURITY.md](SECURITY.md) for the security model and reporting instructions.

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
