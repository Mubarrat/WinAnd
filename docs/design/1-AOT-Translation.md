# Ahead-of-time native translation

## Status and scope

WUGE's external goal is universal execution and coherence for Android x86-64
guest code, whether loaded from ELF or generated or modified at runtime. Static
ELF preparation is implemented for documented instruction forms; dynamic-code
translation, publication, invalidation, and execution protection are partial.
The ART publication hook is a transitional adapter tied to patched ART. The
ART metadata adapter needed to preserve guest PCs, stack maps, exceptions, GC
safepoints, and deoptimization is planned. Stock ART JIT execution and boot
image code execution are not yet verified, so neither is a supported capability.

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
preparation. A second content-addressed cache stores each native library's
verified TLS, syscall, and FIPS plan sidecars. Its key includes the source ELF,
relative staged path, preparation tools and policy, and relevant FIPS inputs.
When a patched ART build changes, the prepared-tree key changes and staging
publishes a new complete generation; unchanged library plans are restored from
the per-ELF cache, while the changed `libart.so` is prepared again. Invalid or
corrupt entries are ignored and regenerated. Set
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
The stager restores Android's `framework/x86_64/boot*.vdex` and APEX
`javalib/x86_64/boot*.vdex` aliases from their parent files when the extractor
omits the image's relative symlinks. This is applied after fresh extraction
and cache restore; `winandsys.aosp_boot_vdex_aliases` covers copy, preservation,
and unrelated-file cases.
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

The ELF loader caches each resolved undefined dynamic-symbol index while
applying relocations, preserving the existing dependency-scoped lookup order
and Bionic fallback. With the same Debug build, two alternating Breezy DAP
profiles measured median framework graph mapping of 797 ms without the cache
and 656 ms with it; framework ELF load fell from 1.00 s to 0.84 s. First-frame
medians were 6.50 s and 6.21 s, respectively, but varied between individual
runs. `WINAND_DISABLE_ELF_IMPORT_CACHE=1` disables the cache only when
`WINAND_PROFILE_ELF=1` for this comparison. The small sample and host variance
make the total-startup change inconclusive.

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
changes through a standalone parser shared with its direct regression tests.
Those tests cover valid fused and empty plans, mismatched source/output
digests, truncated records, invalid record fields, mismatched expected sites,
and changes outside the authorized syscall instruction ranges. Fused records
are passed to the ELF loader, which patches their prepared sites to direct
calls through a register/stack-preserving bridge;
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
Unpatched ART starts with `-Xint`. AOSP's x86-64 JIT emits GS-relative thread
accesses, including runtime entry-point and exception-state accesses. Staged
ELF thunk records do not cover executable memory emitted after startup. ART's
`JitMemoryRegion::CommitCode` can copy generated method bytes through a
writable alias of an existing executable mapping, so a page protection hook
alone cannot identify each method or its ART metadata. The transitional ART
patch provides that boundary, and WUGE's registered publication callback
decodes each code range before entrypoint installation. As a generic backstop,
`mprotect` gaining execute permission also routes through the registered WUGE
translator before exposing the range, but this does not associate ART stack
maps or other method metadata. The current callback supports only aligned
fixed-slot Bionic FS loads and rejects other FS/GS forms and syscalls. It does
not yet translate unmodified ART output, dispatch code by generation, or adapt
ART runtime metadata. JIT therefore remains opt-in and unsafe; generated-code
syscall sites still need explicit translation and verification.
The patched ART build offers a separate opt-in app JIT path. Enabling JIT alone
would not eliminate cold class-loading time because compilation is triggered
after methods become hot.

### Unpatched ART artifact input

CMake accepts an optional WINAND_UNPATCHED_ART_DIR containing libart.so,
the Linux-host dex2oat, checksums, notices, and BUILD-METADATA.txt.
Metadata must identify the pinned ART base and AOSP manifest and declare
art_source_state=unpatched. The validator rejects patch-hash metadata and
checks both files' recorded SHA-256 values and x86-64 ELF headers. The staging
step substitutes that libart.so and stages its matching host tool. The
legacy WINAND_PATCHED_ART_DIR remains available and mutually exclusive.
These hashes and metadata detect mismatches and accidental changes. They are
not a publisher signature and do not prove the ART source was actually built
without modifications. Unpatched ART JIT compatibility remains unverified and
the patch build workflow and validation remain in place.

### ART source patch for direct TLS emission

> **Deprecated transitional mechanism.** `art-winand.patch` is retained for
> the current pinned ART build and artifact provenance checks. New universal
> dynamic-code translation and execution behavior belongs in WUGE. The patch
> will be removed only after unmodified ART JIT output passes the dynamic-code
> correctness gates in [6-Unified-Guest-Execution.md](./6-Unified-Guest-Execution.md).
> This deprecation does not remove source revision, checksum, architecture, or
> compatibility validation for staged ART artifacts.

**Migration status:** only the architectural deprecation is in effect. The
current build script still applies the patch, and CMake still validates the
patch hash in the ART artifact metadata. Generic dynamic-code translation,
generation-aware dispatch, and ART metadata integration have not passed the
unmodified-ART JIT gates, so patch application and patch-specific provenance
validation remain required for the current artifact pipeline.

[`art-winand.patch`](../../art-winand.patch) applies from the root of
AOSP's `platform/art` repository. Its base commit is
`17abc0efe3aaf5bf18abc9de2c3c9d01f7af84d2`, on the
`android17-qpr2-release` branch. The pinned AOSP `platform/manifest` revision
is `ca5ae5d0d9caa5c93c6af2c1770b698ebe58b821`. This aligns the patched ART
source with the Android 17 QPR2 framework image used by WinAnd. The patch was
checked against the exact ART commit before updating the build pins; the
artifact still requires a successful build and Breezy runtime verification.

The patch adds an opt-in x86-64 emitter mode shared by the optimizing
compiler, JNI stub compiler, intrinsics, and compiler-generated trampolines.
Set `WINAND_ART_EMIT_FS_TLS=1` in the process that generates guest code, before
compiler initialization. Default mode generates normal Android GS
instructions. In the opt-in mode, generated code loads the emulated ART
thread base from WinAnd Bionic's `FS:[88]` slot and addresses fields relative
to that pointer. The slot is updated by the existing guest `ARCH_SET_GS`
implementation and is also the source for the existing GS thunks.

Two emission invariants are load-bearing (both verified against crashes):

- `GenerateInvokeRuntime` must not use the default R11 scratch: the
  inline-cache check holds the `InlineCache*` in TMP (R11) across the call,
  and `art_quick_update_inline_cache` reads it from `%r11`. Clobbering it
  with the thread base made the stub write class pointers into `Thread`
  fields. R10 is used directly instead (caller-saved, dead across the call;
  a push/pop save would flip stack alignment and crash callees' aligned SSE
  spills).
- The managed heap must stay below 4GB (compressed references are 32-bit
  negated addresses; JIT'd code unpoisons with `negl`): Bionic's `mmap`
  honors `MAP_32BIT` and below-4GB hints by allocating from the low range.

JIT remains **opt-in** (`runtime.optimization.jit`, default off): with
FS-TLS emission, JIT-compiled code deterministically corrupts values
(object pointers become small integers) during resize-storm churn and
crashes with an access violation in Baker read-barrier checks
(`testb $0x10, [obj+7]`). Emission was verified byte-equivalent to GS
emission modulo the base-load substitution, and the corruption survives
heap-low placement, baseline-only compilation, and OSR disablement; the
exact corruptor (suspected deopt/OSR metadata interaction) is not yet
isolated. Interpreter+AOT paths are stable. The guest FS VEH diagnostics
(`[WinAnd FS] unrecovered AV ...` with module+offset resolution) make
future guest faults identifiable from stderr alone.

Further narrowing (WUGE investigation): with a low JIT warmup threshold the
corruption also fires during startup class init (`String.split` bounds),
and under `WINAND_FS_EMULATE_ONLY=1` the faulting JIT methods show the ART
`Thread*` in an object register (R12/R13) at GC card-mark stores, with no
direct `FS:[88]` load ever targeting those registers
(`WINAND_FS_TRACE_CALLEE_SAVED=1`). Changing the FS ThreadAddress default
scratch to R10 (`WINAND_ART_FS_SCRATCH=r10`) moves the symptom (a
`StackVisitor::GetDexPc` null deref) rather than fixing it. Remaining
suspects: stack-map/native-PC metadata in FS emission and entrypoint
publication under churn. See
[6-Unified-Guest-Execution.md](./6-Unified-Guest-Execution.md).

The CPU-state model is being unified under
[6-Unified-Guest-Execution.md](./6-Unified-Guest-Execution.md): guest
FS/GS bases now also live in a TEB-anchored `GuestThreadState` (with
generation counters bumped by `arch_prctl` setters), runtime FS thunks can
resolve through that anchor when the direct TEB read is probe-validated,
and executable mappings carry generation counters
(`winand_guest_exec_generation`) bumped on publish/unpublish transitions.
The FS/GS thunk formats and the JIT opt-in default above are unchanged
until the storm corruption is root-caused.

The opt-in output reads the emulated ART GS base from WinAnd Bionic's FS slot.
It therefore requires the matching TLS layout and a runtime FS base that can
serve that slot. Translator version 3 accepts the aligned FS slot at offset 88
in both preparation and runtime thunk validation. Older cached app plans
must be regenerated. With the thunk fallback, the Breezy Weather DAP
cache-hit test observed a compiled Application constructor and first
Activity frame. The JIT startup diagnostic confirms configuration only. The ART source patch
now emits its one-time execution marker after a method returns through
`ArtInterpreterToCompiledCodeBridge`, covering app-loader methods reached by
managed-to-managed calls. The DevTools `art_jit_execution` gate requires this
marker plus confirmed Android input dispatch. The pinned ART binary has been
rebuilt from the current patch and its metadata hash matches the repository
patch. The latest DevTools JIT run reaches compiled app methods and the
execution marker, then faults in `libart.so` during Activity construction
before its first frame. An AOT run rendered a first frame before a later ART
access violation. These runs establish that compiled JIT execution begins, but
neither launch path is stable end to end.
The patch does not change prebuilt ART runtime assembly.

App config may set `runtime.optimization.jit_threshold` to an integer from 0 to
65535. WinAnd passes that value to ART as both the JIT warmup and optimize
threshold. At zero, ART selects its JIT-at-first-use mode: the interpreter
calls the compiler synchronously when a compilable method is first entered; a
later call can run its compiled entrypoint. Nonzero thresholds use ART's normal
hotness and asynchronous compilation flow. The default remains ART's own
threshold when the key is omitted. Small values are intended for focused
profiling because they trigger more compilation work; they are not a cold-start
optimization setting. The Breezy `art_jit_execution` gate now posts a click
after the first frame and confirms Android dispatches it and launches
`SearchActivity`. The ART source patch now emits its marker after an app-loader
method returns through `ArtInterpreterToCompiledCodeBridge`, including
managed-to-managed calls. The DevTools gate requires that marker and input
dispatch. An instrumented run reached its first frame in 25.755 seconds with
cold host/runtime caches; an immediate repeat took 8.648 seconds. The cold
profile measured 8.078 seconds for framework ELF loading, 4.328 seconds for
`JNI_CreateJavaVM`, and 5.500 seconds for parallel system typeface
initialization. These phases overlap. Both runs used the previous ART binary,
so neither tested the new marker; the rebuilt artifact still needs end-to-end
verification. Setting
`WINAND_ART_VERBOSE_JIT=1` requests ART's `-verbose:jit` output. The current
Windows log bridge did not surface ART's compiler VLOG messages during the
earlier run.

The repository script `scripts/build-art-wsl.sh` syncs a pinned, explicit
subset of manifest projects for ART, Soong, Bionic, Abseil, GoogleTest headers,
TinyXML2, the Rust/C++ bridge, Rust host toolchain and crate sources, ART native
dependencies including `libcpu_features`, dlmalloc, zstd, procinfo, Rust standard
libraries, SQLite, Expat, Perfetto, StatsD, modules-utils, proto_logging,
JDK 25, legacy Maven jars, and host sysroot,
required system/external
libraries, host tools (including Soong's default Siso executor), bootstrap Go
dependencies, the required PGO profile makefile, and Soong plugin providers for
AIDL, XSD, and compatibility-suite modules, plus GWP-ASan, Scudo, and
optimized string routines and LLVM libc for target libc, `frameworks/native`
for binder dependencies, `system/libartpalette` for ART's platform layer,
`system/libsysprop` and `system/tools/sysprop` for platform properties, and
`system/tools/hidl` for module types used by HIDL declarations discovered in
`frameworks/native`, with `hardware/interfaces`, `system/hardware/interfaces`,
and `kernel/configs` providing their definitions and shared configuration;
it does not sync the full AOSP
platform. It selects the 64-bit Soong-only `module_x86_64` product rather than
a full GSI product,
which would require unrelated device and Virtualization package makefiles. It
checks the exact `platform/art` base, applies the patch for the Soong build,
and reverts it on exit. Older auxiliary projects already present in the sparse
checkout are tolerated and left untouched, but are no longer synced as
build inputs. It explicitly builds the Android x86-64 APEX variant
of `libart.so` and host `dex2oat`; building the full `com.android.art` APEX
would add unrelated image-packaging dependencies. It emits both artifacts,
provenance, checksums, and AOSP notices. Repository projects are initialized with shallow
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
product. It sets Soong's `PRODUCT_SOURCE_ROOT_DIRS` to exclude the serial
service, vehicle HAL, and device compatibility matrices from the standalone
ART build. Those directories depend on ownership metadata and VINTF schemas
outside the sparse source set. The script sets the exclusions in the product
makefile and restores it on exit.
The script disables the unrequested `com.android.runtime` APEX, whose
crash-dump dependencies belong to product packaging, not the requested ART
outputs. The sparse manifest includes `system/sepolicy` because the requested
ART APEX uses its file-context modules. For this standalone target product,
the script temporarily sets `min_sdk_version: "Baklava"` on the shared ART
APEX defaults. All changed or hidden AOSP build files are restored on exit.
The pinned sparse Rust prebuilt checkout no longer defines the
`rust_static_std` C++ defaults module still referenced by `libunwindstack`.
The script temporarily restores that defaults declaration using Soong's
`cc_defaults_rust_static_std` module type, which selects the matching Rust
standard library for host architecture variants, and restores the prebuilt
blueprint on exit.
These are target-only build workarounds and known limitations of the sparse
build; they do not alter the emitted ART library or host compiler binaries.
To build explicitly unpatched ART, set WINAND_ART_SOURCE_STATE=unpatched before
running the same script. It skips applying and reversing art-winand.patch and
writes by default to build/art-prebuilts-unpatched. Its BUILD-METADATA.txt
records art_source_state=unpatched and omits art_patch_sha256. The default
source state remains patched and keeps the existing build/art-prebuilts path.
The optional unpatched output can be selected with WINAND_UNPATCHED_ART_DIR in
CMake. This mode only provides a build and provenance contract. It does not
make unpatched ART JIT supported or change the default runtime artifact.
To obtain the compiled files, run `scripts/build-art-wsl.sh` locally from WSL.
If that build cannot run locally, download the
`winand-art-prebuilts-<commit>` artifact from the latest successful
[Patched AOSP ART artifacts workflow](https://github.com/Mubarrat/WinAnd/actions/workflows/art-winand.yml).
If no usable artifact is available, fork WinAnd, manually dispatch that
workflow in the fork, and download its artifact. Keep `libart.so`, Linux host
`dex2oat`, provenance, checksums, and notices from the same artifact together.

At the pinned ART
revision, `art/NOTICE` is the license text declared in `art/Android.bp`. The
script checks for it before compiling and copies it under both artifact names
required by the existing package format.

Set `WINAND_PATCHED_ART_DIR` to a generated or downloaded artifact directory
to replace the staged APEX `libart.so`. CMake verifies the pinned manifest and
patch hashes, verifies both x86-64 ELF files and their checksums, and includes
the replacement hash in the prepared-tree cache key. It then generates the
regular packed binary plans for the replacement library. The Linux host
`dex2oat` is copied to `winandsys/aosp-tools/linux-x86/` for manual WSL use;
Windows does not execute this host binary. The first-launch app optimizer
invokes the Android x86-64 `dex2oat64` staged in WinAndSys. Matching the
artifact's ART revision with the staged Android framework image remains
necessary for runtime compatibility.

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
gate verifies first-frame-before-generation and then a cache-hit launch. The
patched ART cache-hit test checks that ART executed a compiled app method.
Generation is opt-in; interpreter mode remains the default
and fallback when generation fails. The default cache root
is under `%LOCALAPPDATA%\WinAnd\data`; app configuration can select another
writable location. Cache identity includes ordered APK hashes, staged system
and boot-image identity, target compiler and ART hashes, translator format
version, and compiler options. Original APKs remain byte-identical.
With the corrected DAP harness and overlapping APK source preparation, earlier
Breezy profiles measured 10.05 seconds from launch request to first frame on a
cold cache miss and 10.54 seconds on a validated cache hit. A later profile on
a heavily loaded Windows host measured 19.99 seconds; ART ELF loading took
1.36 seconds, framework ELF loading 4.63 seconds, VM creation 2.64 seconds,
main-thread setup 1.63 seconds, and launcher class/activity setup 4.78 seconds.
The cached OAT alone took about 0.8 seconds in the ELF loader, including 344 ms
of translation across 1.13 million GS/TLS sites. Cache preflight measured 324 ms
in one run and 1.20 seconds in a Release-runtime profile. Interpreter launches
now defer cache hashing and validation until after the first Activity frame,
then retain a cache hit without mapping that OAT. A post-change cache-hit run reached its first frame in 10.28
seconds, with APK class-loader setup at 47 ms; this is not a controlled A/B
comparison because host load differed. These measurements are host-sensitive and do not
demonstrate execution of compiled app methods.

ART keeps platform and boot-image methods interpreted because the staged
Android boot image contains compiled Linux x86-64 methods that have not been
translated for Windows. App execution defaults to `-Xint`; opt-in app JIT and
verified app ODEX execution are separate patched-ART modes. The first-frame
test does not prove JIT compilation or execution. Two JIT-enabled Breezy
profiles reached the first frame in 9.265 and 9.257 seconds, with interpreter
entrypoints in the initial app-method probes. After restoring the boot VDEX aliases, guest
`dex2oat64` finds the boot image but rejects its OAT because that file records
read barriers disabled while the Windows ART runtime uses them; compilation
falls back to imageless mode. This is consistent with an AOSP boot image built
for userfaultfd-based CMC while WinAnd's Windows runtime selects CC with read
barriers when userfaultfd is unavailable. A boot image built for the runtime's
GC mode is required for compiled boot code. The patched runtime can
execute compiled app methods separately while interpreting platform code.
WinAnd does not provide process `fork()`. Its guest `madvise` implementation
therefore accepts `MADV_DONTFORK` and `MADV_DOFORK` as validated no-op hints.
ART uses `MADV_DONTFORK` while setting up the writable data view for the JIT
code cache; rejecting that hint prevents JIT initialization even when the
requested JIT options and TLS translation are valid.
The compiler invocation
inspects ordered APK ZIP central directories, passes each code-bearing base or
split APK as paired `--dex-file` and `--dex-location` arguments, and constructs
the Android `PCL[];PCL[]` class-loader context. Resource-only APKs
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
for Windows. A verified cache hit is retained without mapping its translated
ELF until compiled execution is supported.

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

The runtime parses packed WATLS002 and WATLS003 plans through a standalone
validated parser with direct CTest coverage for hashes, source/image binding,
truncation, malformed anchor fields, and invalid thunk sizes. The C++ prepared
TLS fixture checks GS access and FS access after a simulated FS reset, and
rejects an invalid fixup. Prepared syscall sidecars use a similarly isolated
parser with direct coverage for fused and empty plans, source/output hashes,
record validation, truncation, and unauthorized changes outside syscall
ranges. The ELF execution fixture checks both the existing syscall rewriting path and prepared
`ud2` dispatch, including rejection of unmodified instructions in prepared
mode. A Windows build, real staged AOSP preparation, and an adapter-owned
ART launch are required to validate integration. No runtime speedup or
successful Activity launch is implied by the format change.
