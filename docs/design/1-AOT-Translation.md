# Ahead-of-time native translation

## Status and scope

WinAnd executes x86-64 Android ELF code in a native Windows process. The ELF
loader resolves imports, performs relocations, and maps executable segments.
Android and Windows do not have the same syscall ABI or thread segment
layout. The existing loader replaces decoded Linux `syscall` instructions
with `ud2`, registers their addresses for the guest syscall handler, and
emits thunks for supported guest FS and GS instructions.

Offline staging now uses a native C++ preparer for syscall, FS/GS TLS, and
BoringCrypto records. Plans use packed binary formats; the ART loader has no
JSON plan fallback. `winand app build` embeds syscall artifacts for APK
libraries, and packaged startup verifies and loads supported embedded
application libraries through the ELF loader.
The ART system-library path requires packed AOT TLS plans. BoringCrypto
integrity adjustment remains an explicit compatibility mechanism.

## Combined staged preparation

The standard Windows CMake presets default to AOSP CI build `17087704`, the
Android 17 image last tested with Breezy Weather, for target
`aosp_cf_x86_64_only_phone-userdebug` on `aosp-android-latest-release`. Set
`WINAND_AOSP_CI_BUILD_ID` to another numeric ID to select a submitted build, or
to an empty string to query the latest completed build on that branch. When no
local `WINAND_AOSP_SYSTEM_IMAGE` is configured, CMake downloads the image ZIP
and extracts its `system.img` or `super.img`. The image and extraction tools
stay in the build tree. Raw extracted system files are cached by content under
`%LOCALAPPDATA%/WinAnd/aosp-cache` by default; `WINAND_AOSP_CACHE_DIR` can
select another persistent location. This cache survives CMake clean and is
shared across Debug and Release configurations. The extraction key includes
the image, extraction sources and rules, notices, package reader, and external
extraction tools, but excludes configuration-specific compiled helper binaries.
Prepared AOT reuse follows source and preparation inputs, so switching between
Debug and Release does not by itself invalidate the staged tree. The persistent
cache stores the complete prepared system tree with a per-file SHA-256
manifest; clean builds validate and restore it without rerunning native
preparation. Set
`WINAND_FETCH_AOSP_PREBUILTS=OFF` for offline builds. The AOSP
staging target runs `winand_native_prep aot-plan` on each x86-64
shared object in the private extracted tree. It emits packed FS/GS thunk
templates and, when syscall instructions exist, the binary syscall plan and
same-size translated ELF. For `libcrypto.so`, staging then verifies the
original BoringCrypto HMAC and emits a binary FIPS plan. If preparation fails,
the existing published system tree stays in place. Convenience copies receive
their matching binary sidecars. Unsupported decoded forms fail preparation.
The Cygwin-based EROFS extractor is checked for its adjacent `cygwin1.dll`;
Windows `STATUS_DLL_INIT_FAILED` (`0xc0000142`) is retried up to two times to
recover from transient child-process startup failures on CI runners. Other
EROFS errors stop staging with the child's captured output.
The loader binds Windows TLS displacements at load time. See the
[staging guide](../../winand/SUPPORT.md#offline-native-preparation) for tool
and layout configuration.

At runtime, the Bionic TLS layer checks CPUID FSGSBASE support and performs a
guarded WRFSBASE, `SwitchToThread()`, and RDFSBASE round-trip once. If the base
survives, guest entry scopes bind the Bionic TLS block directly and the ELF
loader leaves prepared FS instructions unchanged. Otherwise it installs the
prepared FS thunk branches. `pthread_create` uses the same guest entry scope.
GS always uses AOT thunks and VEH recovery; WinAnd never writes the Windows
GS base. The translated guest GS base is stored per guest thread and survives
entry-scope boundaries, while new threads start with a zero base. Fused
syscalls use direct-call bridges and standalone sites retain `ud2` plus VEH
dispatch. Startup diagnostics and `winand doctor --json` report
`fs_mode=wrfsbase|aot_thunk` and `syscall_mode=fused_call+veh`.

## Performance findings and proposed work

The Breezy Weather Debug DAP comparison measured these totals across 296
plan reads.

| Phase | JSON | Packed |
| --- | ---: | ---: |
| File open and mapping | 0.08 s | 2.32 s |
| Decoding and JSON parsing | 125.85 s | 3.78 s |
| CNG SHA-256 | 0.11 s | 0.17 s |
| Remaining validation | 53.21 s | 19.61 s |
| Total | 179.25 s | 25.89 s |

The residual timer includes work beyond bounds and sortedness checks, such as
record materialization. Profile those operations before choosing an optimization.
These measurements do not isolate the TLS displacement writes.

The ART bridge now discovers the `DT_NEEDED` graph before mapping and relocates
independent libraries in dependency-depth waves. A wave uses a bounded pool
with a configurable limit from 1 to 32 (default 16), capped by the host's
reported hardware concurrency.
Unresolved-import audit mode stays serial because it collects shared reports.
The loader publishes each completed wave before starting its dependents, then
runs ELF initializers sequentially in dependency-first order. Mapping failure
removes images already published from that graph before returning the error.
The adapter's structured `elf.dependency_graph.mapped` event records image,
wave, worker-limit, and mapping-time details; `WINAND_PROFILE_ELF=1` also prints
dependency discovery, source-read, mapping, and initializer timings. Five
packaged Breezy Weather DAP profiles mapped 235 framework images across 21
waves in 2.36–2.78 seconds with 16 workers. Full graph discovery took 134–137
ms, including 15–16 ms reading ELF sources. This makes discovery a smaller
optimization target than mapping and the measured ART startup phases.

- **Offline SIMD scanning.** Benchmark AVX2 candidate filtering in file-backed
  executable ranges against the existing scanner and decoder. Prefix bytes
  can occur inside operands or data. Only decoded instructions at confirmed
  boundaries may create patch records. Keep a scalar path for unsupported CPUs.
- **Parallel plan verification.** Measure a bounded worker pool for independent
  sidecar reads, hashing, and record validation. Publish results in loader order
  and retain the existing integrity checks.
- **Parallel ELF mapping.** Implemented in the ART bridge as graph discovery,
  dependency-depth mapping waves, and sequential dependency-first
  initialization. Remaining verification is a successful real-ART launch and
  a before/after timing comparison. Cycles are rejected during graph discovery;
  per-image import lookup remains limited to that image's declared dependency
  scope, and TLS registration is synchronized by the Bionic TLS registry.

SIMD scanning remains a proposal. Parallel ELF loading is implemented, but no
speedup estimate has been verified yet.

## Prepared syscall images

`winand app build` prepares syscall artifacts automatically for x86-64 APK
libraries. It writes derived records under `.winand/prepared/` in the existing
`WINANDEX` expansion section and binds each binary plan to its source ELF,
derived ELF, and outer package hashes. Build and EXE update both use the same writer.
The CLI locates LLVM objdump through `PATH` or `WINAND_LLVM_OBJDUMP` when a
library has candidate syscall bytes. The original file is never
rewritten. The decoder examines a snapshot of the hashed file. Only decoded
`syscall` instructions in executable, file-backed ELF segments can become
`ud2`; a raw byte search is used only to avoid unnecessary disassembly.
LLVM instruction bytes are parsed as complete two-digit tokens before they
are checked against the source ELF. The preparer also re-decodes the confirmed
GS load boundary for ART instructions whose prefix bytes overlap the load.

For staged runtime libraries, the preparation tools publish adjacent files:

- `library.so.winand-syscalls.bin`: versioned `WASYSP01` little-endian header,
  original ELF, source package, and translated ELF SHA-256 digests, followed by
  fixed-width standalone and fused syscall records. A fused record represents
  exactly `mov eax, imm32; syscall` and includes its virtual address, file
  offset, syscall number, and instruction size.
- `library.so.winand-syscalls.elf`: a same-size copy with the trap opcodes.
  Standalone and fused syscall opcodes are changed to `ud2` in this prepared
  file. Libraries with no decoded syscalls do not need an executable copy.

The manifest is published last. Each file is replaced atomically, but a
pair is not a transactional update. A launch racing preparation can fail
integrity verification. Do not prepare and launch the same staging tree
concurrently. Preparation currently rechecks all inputs when invoked. If LLVM rejects stripped
symbol section metadata, the syscall tool retries using conservative
symbol-index normalization in the decoder-only snapshot. The original file
and byte verification remain unchanged.

The ART bridge memory-maps and validates the binary header, counts, hashes,
record sizes, source opcodes, syscall immediates, and allowed translated-byte
changes. Fused records are passed to the ELF loader, which patches their
prepared sites to direct calls through a register/stack-preserving bridge;
standalone records retain `ud2` and the VEH path. App-library artifact
extraction and automatic APK FS/GS preparation remain incomplete.

With no syscall plan or translated image, the loader uses original encoding
and the standalone syscall addresses carried in `.winand-tls.bin`. AOT staging
emits a syscall record for every fused site. An orphan image, stale original
digest, bad prepared digest, incompatible plan, or unexpected opcode fails
loading. The syscall artifact does not replace the required packed AOT TLS
plan or the existing FS and GS recovery mechanisms.

The disassembly-based preparation is not a proof that every executable
byte is reachable code or that all runtime-generated instructions have been
identified. Guest JIT code and self-modifying code need separate treatment.
ART currently starts with `-Xint`. AOSP's x86-64 JIT emits GS-relative thread
accesses, including runtime entry-point and exception-state accesses. Staged
ELF thunk records do not cover executable memory emitted after startup, and
the Bionic `mprotect` path is not a JIT publication translator. ART's
`JitMemoryRegion::CommitCode` can copy generated method bytes through a
writable alias of an existing executable mapping. A page protection hook
alone cannot identify or intercept each method publication. Translation
needs the exact instruction range before the method entry point is installed.
Therefore
removing `-Xint` before adding a runtime code-cache publication hook, a
validated decoder/translator, and regression coverage would allow generated
code to read or write Windows' GS-based TEB instead of guest ART thread state.
Generated-code syscall sites also need explicit translation and verification.
The JIT remains disabled until these paths are implemented. Enabling JIT alone
would not eliminate cold class-loading time because compilation is triggered
after methods become hot.

### ART source patch for direct TLS emission

[`art-winand.patch`](../../art-winand.patch) applies from the root of
AOSP's `platform/art` repository. Its base commit is
`b753cf97923c3695338d21466fa14c57b480a59a`, on the `android17-release`
branch. The pinned AOSP `platform/manifest` revision is
`ad156f32caaa06dae91c02d443f6a8fe210eaa54`, which selects that release
branch. The later `android-latest-release` manifest update selected
`android17-qpr2-release`, whose ART revision does not match this patch base.
The system-image staging path currently follows `android-latest-release`, so
the artifacts built from `android17-release` are not established as compatible
with the newer QPR2 image. A successful ART build does not validate replacing
QPR2's `libart.so` with this artifact; runtime integration must wait for a
matching ART patch base or explicit compatibility verification.

The patch adds an opt-in x86-64 emitter mode shared by the optimizing
compiler, JNI stub compiler, intrinsics, and compiler-generated trampolines.
Set `WINAND_ART_EMIT_FS_TLS=1` in the process that generates guest code, before
compiler initialization. Default mode generates normal Android GS
instructions. In the opt-in mode, generated code loads the emulated ART
thread base from WinAnd Bionic's `FS:[88]` slot and addresses fields relative
to that pointer. The slot is updated by the existing guest `ARCH_SET_GS`
implementation and is also the source for the existing GS thunks.

The opt-in output requires WinAnd's hardware FS path and the matching TLS
slot layout. AOT products using this ABI must be kept separate from ordinary
Android OAT products and excluded from runtimes that cannot provide that
layout. The runtime does not yet select this mode, enable JIT, or accept those
OAT products. The patch does not change prebuilt ART runtime assembly.

The repository script `scripts/build-art-wsl.sh` syncs a pinned, explicit
subset of manifest projects for ART, Soong, Bionic, Abseil, GoogleTest headers,
TinyXML2, the Rust/C++ bridge, Rust host toolchain and crate sources, ART native
dependencies including `libcpu_features`, dlmalloc, zstd, procinfo, Rust standard
libraries, SQLite and host sysroot,
required system/external
libraries, host tools (including Soong's default Siso executor), bootstrap Go
dependencies, the required PGO profile makefile, and Soong plugin providers for
AIDL, XSD, and compatibility-suite modules; it does not sync the full AOSP
platform. It selects the 64-bit Soong-only `module_x86_64` product rather than
a full GSI product,
which would require unrelated device and Virtualization package makefiles. It
checks the exact `platform/art` base, applies the patch for the Soong build,
and reverts it on exit. It emits `libart.so`, host `dex2oat`, provenance,
checksums, and AOSP notices. Repository projects are initialized with shallow
history (`repo init --depth=1`). The `dex2oat` artifact is the Linux host tool
that runs under WSL to generate app OAT files, not target `dex2oat64`. The
script temporarily sets `unsafe_ignore_missing_latest_api: true` on the
unrequested `service-art` Java library because this sparse target build does
not include its released API snapshots. It restores that AOSP blueprint on
exit. This bypasses the module's API compatibility check; it does not build or
validate `service-art`. It also disables Error Prone for the unrelated ART
`ahat` host tool, avoiding its external Error Prone dependency graph, and
temporarily excludes the fake StatsD APEX fixture used only by ART chroot
tests, whose product-specific properties fail validation for this standalone
product. It disables the unrequested `com.android.runtime` APEX, whose
crash-dump dependencies belong to product packaging, not the requested ART
outputs. The sparse manifest includes `system/sepolicy` because the requested
ART APEX uses its file-context modules. For this standalone target product,
the script temporarily sets `min_sdk_version: "Baklava"` on the shared ART
APEX defaults. All changed or hidden AOSP build files are restored on exit.
These are target-only build workarounds and known limitations of the sparse
build; they do not alter the emitted ART library or host compiler binaries.
manual GitHub Actions workflow runs the same
script. The sparse build has not yet completed successfully in this checkout,
and its actual disk needs remain unmeasured, so the patch outputs and patched
runtime are not build- or runtime-verified. The current Windows runtime still
uses interpreter mode.

Set `WINAND_PATCHED_ART_DIR` to a generated or downloaded artifact directory
to replace the staged APEX `libart.so`. CMake verifies the pinned manifest and
patch hashes, verifies both x86-64 ELF files and their checksums, and includes
the replacement hash in the prepared-tree cache key. It then generates the
regular packed binary plans for the replacement library. The Linux host
`dex2oat` is copied to `winandsys/aosp-tools/linux-x86/` for manual WSL use;
Windows does not execute it, and WinAnd does not yet invoke it to compile APK
DEX files. Matching the artifact's ART revision with the staged Android
framework image remains necessary for runtime compatibility.

### Stock ART OAT loading status

Stock ART's `DlOpenOatFile` calls `android_dlopen_ext` for executable OAT ELF
files. Its `OatFileAssistant` checks the OAT's DEX and boot-classpath state
before ART asks the linker to map the file. WinAnd's guest linker accepts the
stock call forms (`FORCE_LOAD` with or without `USE_NAMESPACE`) for absolute
`.odex` paths under the staged `/system` and `/apex` trees, the WinAnd data
root, or the current app's extracted package directory. It sends an accepted
file through the existing ELF loader, which requires and validates the
adjacent packed TLS plan and any syscall plan before mapping translated bytes.
Paths outside those roots, path traversal, non-`.odex` files, unsupported
extension flags, and missing files are rejected. The current image cache still
reuses a mapping when ART force-loads the same canonical path more than once;
distinct paths receive distinct mappings. Stock ART remains in `-Xint` mode.

This implements the OAT load dispatch boundary, not verified OAT production.
The normal AOSP system-image download does not provide the Linux host
`dex2oat` executable; the optional host tool is currently staged only with a
validated `WINAND_PATCHED_ART_DIR`. `winand app build` does not invoke that
host tool. Runtime-owned generation is described below. AOSP staging
prepares native translation plans for staged shared libraries and the target
`dex2oat64`/`oatdump` tools. It does not pre-plan system `.odex` files: their
method ranges require target `oatdump` metadata, and ART currently remains in
`-Xint` mode.
ART's own OatFileAssistant remains responsible for rejecting stale DEX,
boot-image, and class-loader-context metadata before the linker callback.

### First-launch app OAT generation (partially implemented)

App OAT generation belongs to the installed WinAndSys runtime, not the
`winand` package-building CLI. WinAndSys now selects the Android-target
`/apex/com.android.art/bin/dex2oat64` from the staged Android 17 image and
executes it through `winand_aot_worker.exe` and the guest ELF process runner.
This does not use the Linux host `dex2oat`, WSL, or a virtual machine.

The runtime persists APK sources and checks for a verified ODEX cache before
ART starts. On a cache miss, it starts the app in the interpreter, renders the
first Activity frame, then runs target `dex2oat64`, derives ODEX/VDEX outputs,
runs the packed TLS/syscall planner, and publishes a validated cache
generation in the background. It does not replace OAT/VDEX files while ART has
them mapped; the next launch validates the cache and installs its files before
ART starts. Shutdown cancels active guest-tool processes and leaves the
interpreter app running if background preparation fails. The opt-in Breezy DAP
gate verifies first-frame-before-generation and then a cache-hit launch that
loads the OAT before its first frame. Generation is opt-in; interpreter mode
remains the default and fallback when generation fails. The default cache root
is under `%LOCALAPPDATA%\WinAnd\data`; app configuration can select another
writable location. Cache identity includes ordered APK hashes, staged system
and boot-image identity, target compiler and ART hashes, translator format
version, and compiler options. Original APKs remain byte-identical.
With the corrected DAP harness and overlapping APK source preparation, the
Breezy gate measured 10.05 seconds from launch request to first frame on a
cold cache miss and 10.54 seconds on a validated cache hit; cache preflight
measured 27 ms and 326 ms respectively. Background ODEX generation completed
108.2 seconds after the cold first frame. The cache-hit timing does not
demonstrate execution of compiled app methods.

The runtime deliberately keeps ART in `-Xint` for both modes. The staged
Android boot image contains compiled Linux x86-64 methods that have not been
translated for Windows; disabling `-Xint` makes system-context initialization
fail before the app class loader is created. ART can still map the prepared app
ODEX through the guest linker, but the first-frame gate verifies ODEX loading,
not execution of its compiled app methods. Compiled app-code execution remains
blocked on boot-image and generated-code translation. The compiler invocation
inspects ordered APK ZIP central directories, passes each code-bearing base or
split APK as paired `--dex-file` and `--dex-location` arguments, and constructs
the matching Android `PCL[path:...]` class-loader context. Resource-only APKs
are omitted from dex2oat inputs while all ordered APK hashes remain in cache
identity. Unit tests cover DEX entry detection, resource-only filtering,
ordering, and malformed ZIPs. The Breezy end-to-end gate still covers one APK;
code-bearing split ODEX loading has not yet been verified through ART.

The app-config parser has an implemented foundation: it accepts
`runtime.optimization.mode` as `interpreted` or `aot`, with `interpreted` as
the default, plus an optional absolute `runtime.optimization.cache_directory`.
Without an override, the cache resolves to `<WinAnd data root>/dalvik-cache`.
`runtime.loading.elf_workers` independently selects a bounded 1–32 worker
limit for parallel ELF mapping (default 16, clamped to available hardware
threads); initializers remain dependency-ordered.
WinAndSys also now has a bounded `WNAOT001` cache manifest, SHA-256 cache keys
covering ordered APK splits, system and boot-image inputs, compiler identity,
compiler options, and translator version, plus artifact validation for ODEX,
VDEX, TLS plan, and paired syscall outputs. A generation is copied into a
unique same-volume temporary directory, rehashed, manifested, and atomically
renamed while a per-key Windows file lock serializes publishers. Cache and
compiler selection are connected to app launch. `-Xint` remains enabled even
when an app OAT is prepared because platform boot-image code is not translated
for Windows. A successful OAT-loaded first frame is not evidence that compiled
app methods executed.

## Integrity and trust

The source digest describes the original ELF bytes. The translated digest
describes the prepared artifact. Neither changes the original APK or APEX
archive, its signature, or its publisher identity. A local manifest binds
those two representations for corruption and stale-artifact detection. It
is not a signature or an authentication mechanism against an attacker
able to modify both the artifact and its manifest. The WinAnd process and
its staging directories retain the existing trusted-code security model.
Publisher signature verification and guest application self-integrity
checks are separate concerns; the runtime must not misrepresent modified
bytes as publisher-signed originals.

Future package preparation should verify the original package according
to the applicable trust policy and bind every derived native artifact to
its source entry, ABI, translator format and target runtime compatibility.
Original packages must remain byte-identical. Preparation should publish
complete generations atomically, with a distinct cache key for each ABI,
translator version, and source hash.

## Packed FS and GS TLS plans

`winand_native_prep.exe aot-plan <elf> --objdump <path>` decodes the original
x86-64 ELF and emits `.winand-tls.bin` (`WATLS002`). It records the source ELF
hash, translated syscall-image hash, payload hash, and fixed-width records for
supported FS and GS instructions. A record contains its virtual address,
target thunk address, exact original and replacement bytes, a precompiled thunk,
and the two host-dependent TLS displacement fixups. The 115-byte records use
64-byte thunk slots in the image's reserved executable tail. The loader checks
the hashes, sizes, source bytes, record order, patch bounds, and fixups, then
binds the Windows TLS index and slot displacement. It does no instruction
decoding or thunk synthesis at load time.

The offline preparer disassembles a disposable ELF snapshot. If an ordinary
symbol section index points beyond the section table, it changes that index to
`SHN_ABS` in the snapshot so LLVM objdump can decode the executable sections.
It refuses to normalize symbol metadata overlapping executable sections.
An executable load segment can contain both code sections and symbol metadata.
The
original ELF, its hash, and the bytes checked against disassembly remain
unchanged.

Every successfully prepared x86-64 shared object receives a packed TLS plan,
including an empty plan when no supported FS/GS sites are found. Unsupported
decoded forms fail preparation with the library path, instruction address, and
bytes in the staging error. The current compiler covers fixed-slot 64-bit FS
loads and the existing GS emitter forms; indexed FS memory operations (for
example, `movl %fs:0x4(%rbx), %eax`) are not supported. AOSP copies of the
SONAMEs routed to `libbionic-win.dll` (`libc.so`, `libm.so`, `libdl.so`,
`libdl_android.so`, `libstatspull.so`, and `libstatssocket.so`) are excluded
from native AOT preparation because the ART loader never maps them. This
allows AOSP bootstrap `libc.so` to contain indexed FS operations without
blocking staging. Such operations remain unsupported for other guest ELFs;
WRFSBASE can execute original FS instructions only on hosts where its runtime
probe succeeds, and a compatible AOT/VEH fallback for those forms remains
unimplemented.
Each TLS record is represented with inline fixed-size buffers. The loader
validates the GS and FS address sequences and checks cross-plan overlaps in
linear time. It memory-maps binary plans only; there is no JSON plan fallback.

On hosts where the one-time FSGSBASE probe succeeds, every guest entry binds
the thread's Bionic TLS block with WRFSBASE and prepared FS instructions remain
unchanged. The entry scopes include the ART launch thread and the Bionic
pthread_create wrapper. If the probe fails, the loader binds prepared FS
thunks instead. GS always uses prepared thunks with the Windows TEB preserved
in GS and Level 2 VEH recovery available. The runtime never executes WRGSBASE.

Fused syscall sites use direct-call bridges and standalone sites retain `ud2`
plus VEH dispatch. Startup diagnostics and `winand doctor --json` report
`fs_mode=wrfsbase|aot_thunk` and `syscall_mode=fused_call+veh`.

## APK native-library preparation

`winand app build` embeds packed FS/GS plans for x86-64 APK libraries and
syscall artifacts where needed. It uses `winand_native_prep.exe` beside the
CLI and requires LLVM objdump for native preparation. At packaged startup
the bridge reads the expanded records, checks the launch packages, and stages
the original ELF and binary plans in a temporary directory for the existing
ELF loader. It maps supported app libraries and runs ELF constructors before
creating the VM. App dependencies are searched after system directories. The
APK `DexClassLoader` receives the app native-library directory; actual app
JNI/native loading remains dependent on supported linker namespace behavior
and the libraries' prepared plans. Rebuild older packages that contain native
libraries without TLS plans. APK-specific FIPS preparation is not supported.
`winand app run` forwards manifest launch metadata using the V2 runtime ABI
and stages the APK bytes, but does not prepare or load application-native
libraries on demand. The former standalone APK preparation tool has been
removed. Packaged-startup preparation is implemented; direct-run native
preparation remains planned.

## BoringCrypto expected integrity hash

Android BoringCrypto uses its own HMAC-SHA256 over the module's linker-defined
text range and, in shared-library builds, a separate read-only data range.
The shared form includes the little-endian 64-bit length before each range.
See the upstream [integrity check](https://boringssl.googlesource.com/boringssl/+/refs/heads/fips-20260604/crypto/fipsmodule/bcm.cc)
and [build-time hash injector](https://boringssl.googlesource.com/boringssl/+/refs/heads/fips-20260604/util/fipstools/inject_hash/inject_hash.go).
The whole-file SHA-256 plan binding is not this guest self-integrity value.

AOSP staging runs the native commands for libcrypto.so after AOT planning:

~~~powershell
winand_native_prep.exe aot-plan <libcrypto.so> --objdump <llvm-objdump>
winand_native_prep.exe fips-plan <libcrypto.so> [--layout <layout.bin>]
~~~

The original module must pass its embedded expected HMAC before
`.winand-fips.bin` is published. Version 2 (`WAFIPS02`) binds the source ELF
hash, exact linker symbol addresses, original HMAC, translated HMAC for the
AOT FS path, and translated HMAC for the WRFSBASE path. Both translated
hashes project only verified syscall and TLS instruction changes. No source
file is modified. Runtime selects the expected hash matching its FS mode,
validates the original and translated HMAC with Windows CNG, and updates only
the digest field in a private executable copy.

Unstripped ELF symbols can be read directly. For stripped libraries, pass
`--layout <layout.bin>` or set `WINAND_FIPS_LAYOUT_DIR` to a directory
containing source-hash-named binary layouts. WALAY001 is an 80-byte record:
its magic, the original ELF SHA-256, and five little-endian ELF virtual
addresses for text start/end, expected digest, and optional read-only data
start/end. Obtain these values from the matching unstripped build or linker
map. Layout hashes and the original HMAC are checked before publication.
Missing or mismatched layouts, older integrity algorithms, and mutable or
relocated protected ranges are unsupported.

The runtime requires a complete packed TLS plan for prepared BoringCrypto.
It checks the plan's source hash and selected expected HMAC before updating the
private image. It does not hash arbitrary mapped memory, bypass the BoringCrypto
self-test, or modify the original ELF, APK, or APEX.

**This is a WinAnd compatibility mechanism, not FIPS certification.** A
translated module is not the original validated BoringCrypto build. The
original and translated HMACs and local binary plan do not establish publisher
authentication. The Windows C++ CTest target winand_runtime.elf_execution
covers the HMAC implementation and prepared-image changes. Constructor
execution still requires a real ART launch with a matching BoringCrypto layout.
## Package integration (planned)

| Launch path | Intended preparation time |
| --- | --- |
| AOSP system libraries and bundled guest libraries | System preparation/build |
| `winand app build` | Package build, including supported native APK entries |
| `winand app install` and updates | Install/build transaction before publishing |
| Normal prepared executable launch | Verify, map, relocate, bind fixups and register |
| `winand app run` | Prepare application-native libraries on demand; reuse prepared system libraries |

Remaining integration needs package-builder invocation, split identity and
trust policy, storage/overlay versioning, runtime consumption and dependency
resolution for application libraries, application class-loader integration,
and prepared-only launch policy. The standalone tool does not change the
package format or app launch/installation behavior.

## Debugging and verification

Syscall rewriting preserves ELF size, symbol addresses, program headers,
and the original host path published by the ELF debug mapping. A debugger
can see `ud2` in the loaded image where the original symbol file shows
`syscall`. The runtime handles only registered guest trap addresses; other
illegal instructions must retain their normal exception behavior.

The C++ prepared TLS fixture
checks GS access and FS access after a simulated FS reset, and rejects an
invalid fixup. The ELF execution
fixture checks both the existing syscall rewriting path and prepared
`ud2` dispatch, including rejection of unmodified instructions in prepared
mode. A Windows build, real staged AOSP preparation, and an adapter-owned
ART launch are required to validate integration. No runtime speedup or
successful Activity launch is implied by the format change.
