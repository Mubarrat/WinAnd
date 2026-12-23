# Ahead-of-time native translation

## Status and scope

WUGE's external goal is universal execution and coherence for Android x86-64
guest code, whether loaded from ELF or generated or modified at runtime. Static
ELF preparation is implemented for documented instruction forms. Overall WUGE
completion is estimated at 40%; dynamic-code translation, publication,
invalidation, and execution protection remain incomplete as described in
[the WUGE invariant estimates](6-Unified-Guest-Execution.md#architecture-conformance-estimates).
The experimental ART inline detour was removed because it returned an
out-of-cache shadow without ART metadata or execution-lifetime integration. No
ART publication adapter is active. ART JIT requests fail explicitly until
WUGE's entry dispatch, metadata, invalidation, and reclamation requirements are
implemented. Stock ART JIT and boot-image code execution are not supported or
verified.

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
When the selected ART build changes, the prepared-tree key changes and staging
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

The native-plan cache identity includes the staged source ELF, preparation
policy, worker script, and the `winand_native_prep` executable hash. Rebuilding
the preparer therefore invalidates cached plans for that staging generation;
those plans must be regenerated before the complete prepared tree can be
published. This explains longer staging after translator changes, but no
before-and-after timing has been captured for the latest run. Interrupted-run
receipts now include the per-library preparation policy hash as well as source
and sidecar digests, so an old receipt cannot republish outputs under a new
policy. Cache identity must not be relaxed to reuse outputs produced by
different translation code.
The latest reported run stopped at
`apex/com.android.art/lib64/libart.so`, virtual address `0x22c9e1`, on
`65 ff 14 25 d8 01 00 00` (`call gs:[0x1d8]`). The decoded instruction is an
indirect guest call; current preparation rejects it because there is no
generation-aware target resolver and call/return lease protocol. Staging this
image cannot complete until that WUGE path is implemented. Do not treat the
error as an unsupported-but-safe exception or publish a framework bundle from
an incomplete prepared tree.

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

At runtime, the Bionic TLS layer keeps guest FS and GS bases in the per-thread
`GuestThreadState`; guest entry scopes do not change Windows FS or GS. Prepared
FS and GS sites use thunks, and `winand doctor --json` reports
`fs_mode=guest_state_thunks`. The existing guest GS base is retained per guest
thread. Fused syscalls use direct-call bridges and standalone sites retain
`ud2` plus VEH dispatch. This is selected-site AOT translation, not complete
WUGE coverage: indexed segment accesses outside supported templates and
unmediated code entrypoints remain unsupported.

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

- `library.so.winand-syscalls.bin`: versioned `WASYSP03` little-endian header,
  original ELF, source package, and translated ELF SHA-256 digests, followed by
  fixed-width standalone and fused syscall records. A fused record represents
  exactly `mov eax, imm32; syscall` and includes its virtual address, file
  offset, syscall number, and instruction size. The version commits to the
  scanner's system-instruction policy; the runtime rejects older v1/v2 plans.
- `library.so.winand-syscalls.elf`: a same-size copy with the trap opcodes.
  Standalone and fused syscall opcodes are changed to `ud2` in this prepared
  file. A syscall plan is emitted even when the executable-section scan finds
  no syscall instructions; the source hash and coverage flag bind that result.
  Libraries with no decoded syscalls do not need an executable copy.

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
ART emits GS-relative thread accesses, including runtime entry-point and
exception-state accesses. Staged ELF thunk records do not cover executable
memory emitted after startup. ART's
`JitMemoryRegion::CommitCode` can copy generated method bytes through a
writable alias of an existing executable mapping, so a page protection hook
alone cannot identify each method or its ART metadata. No ART source adapter
calls the WUGE publication API in the stock runtime. As a generic backstop,
`mprotect` gaining execute permission routes the requested range through the
registered WUGE translator before exposing it, but the ART dual-mapped JIT does
not make that transition for each method. The translator supports selected FS
and GS forms and syscalls, and rejects unsupported instructions. It does not
dispatch code by generation or adapt ART runtime metadata. ART JIT requests
fail before VM creation; compiled-method execution is unverified.
Enabling JIT alone would not eliminate cold class-loading time because
compilation is triggered after methods become hot.

### Stock ART artifacts and source patch removal

The default runtime uses unmodified ART from the pinned Android 17 system
image. Both former ART source patch files have been removed, along with the
ART build scripts and ART-specific workflows; no ART source patch is applied
by any build path. Git history retains the former implementations.

`WINAND_UNPATCHED_ART_DIR` optionally accepts an externally built stock ART
artifact set containing `libart.so`, Linux-host `dex2oat`, `BUILD-METADATA.txt`,
`SHA256SUMS`, and AOSP notices. The validator binds the set to the pinned AOSP
manifest and ART base revisions, requires `art_source_state=unpatched`, verifies
artifact hashes and x86-64 ELF headers, and rejects old patched-source
provenance. These hashes detect stale or corrupted files; they are not publisher
signatures. `WINAND_PATCHED_ART_DIR` is rejected and should be cleared from old
CMake caches.

The old compiler workaround changed ART's x86-64 code generation to use
WinAnd-specific TLS accesses. WUGE's replacement is runtime-side guest-code
translation and coherence. Current translation supports selected dynamic FS
loads and syscalls, while ART GS accesses fail closed. The stock ART dual-mapped
JIT writes through writable aliases without a per-method `mprotect` transition;
WinAnd does not yet observe those writes, dispatch entries by generation, or
translate ART stack maps and GC metadata. Stock compiled-method execution is
therefore unverified. App JIT requests fail explicitly pending complete WUGE
integration.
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
distinct paths receive distinct mappings. Apps use ART's interpreter by
default; enabling the app JIT remains unverified with the stock translator.

This implements the OAT load dispatch boundary, not verified OAT production.
The normal AOSP system-image download does not provide the Linux host
`dex2oat` executable; the optional host tool is staged with a validated ART
artifact override. `winand app build` does not invoke that
host tool. Runtime-owned generation is described below. AOSP staging
prepares native translation plans for staged shared libraries and the target
`dex2oat64`/`oatdump` tools. It does not pre-plan system `.odex` files: their
method ranges require target `oatdump` metadata, and ART currently remains in
`-Xint` mode.
ART's own OatFileAssistant remains responsible for rejecting stale DEX,
boot-image, and class-loader-context metadata before the linker callback.

### First-launch app OAT generation (50% implemented)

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
gate verifies first-frame-before-generation and then a cache-hit launch. A
successful cache-hit execution of compiled app methods has not been verified
with stock ART.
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
translated for Windows. App execution defaults to `-Xint`; JIT can be requested
through stock ART but its compiled execution is unverified. The first-frame
test does not prove JIT compilation or execution. Two JIT-enabled Breezy
profiles reached the first frame in 9.265 and 9.257 seconds, with interpreter
entrypoints in the initial app-method probes. After restoring the boot VDEX aliases, guest
`dex2oat64` finds the boot image but rejects its OAT because that file records
read barriers disabled while the Windows ART runtime uses them; compilation
falls back to imageless mode. This is consistent with an AOSP boot image built
for userfaultfd-based CMC while WinAnd's Windows runtime selects CC with read
barriers when userfaultfd is unavailable. A boot image built for the runtime's
GC mode is required for compiled boot code. Compiled app ODEX execution is not
verified with the current stock runtime.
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
`runtime.loading.elf_workers` independently selects a bounded 1–64 worker
limit for parallel ELF preparation and mapping (default 64, clamped to the
active logical-processor count and current dependency wave). Windows reports
SMT siblings as logical processors, so Hyper-Threading systems can use up to
two workers per physical core without double-counting. Initializers remain
dependency-ordered.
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

`winand_native_prep.exe aot-plan <elf> --objdump <path>` uses LLVM objdump and
the sibling `llvm-readobj.exe` to derive function extents from unwind metadata,
then decodes the original x86-64 ELF and emits `.winand-tls.bin` (`WATLS007`).
The loader requires WATLS007 for execution admission. WATLS005/006 already
encode the documented Windows TLS API thunks but lack the current
executable-coverage admission record; WATLS001-004 also predate that thunk
contract. Reprepare older artifacts before loading. The plan records the
source ELF hash, translated syscall-image hash, payload hash,
and fixed-width records for supported FS/GS memory sites and direct guest
segment-base instructions. A record contains its virtual address, target
thunk address, exact original and replacement bytes, a precompiled thunk, and
the API-helper binding offset. The 309-byte records use 256-byte thunk slots
in the image's reserved executable tail. The loader checks hashes, sizes,
source bytes, record order, and patch bounds. For segment-base records it
re-decodes the original instruction and verifies the replacement and thunk
against the shared emitter before binding the documented
`winand_guest_thread_state_current` helper. It does no thunk synthesis at load
time.

WATLS007 carries the source-bound executable-coverage admission record and
policy version. WATLS005/006 remain parseable for diagnostics but cannot admit
an ELF image for execution. The underlying host-segment safety analysis still
rejects unsupported selector semantics. The
disassembly pass routes explicit FS/GS selector-register operands through the
shared decoder and rejects them because their guest selector semantics are not
implemented. WATLS004 plans predate that check and are rejected so a cached
plan cannot silently bypass it.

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
bytes in the staging error. The shared translator covers supported absolute and based/indexed FS/GS
register `MOV`, `MOVZX` word loads, word stores, 32-bit locked
compare-exchange forms, and qword pushes. These forms preserve 64-bit or
32-bit address size, including modulo-2^32 effective-offset calculation before adding the
guest segment base. Other decoded forms remain fail-closed. AOSP copies of the
SONAMEs routed to `libbionic-win.dll` (`libc.so`, `libm.so`, `libdl.so`,
`libdl_android.so`, `libstatspull.so`, and `libstatssocket.so`) are excluded
from native AOT preparation because the ART loader never maps them.
Each TLS record is represented with inline fixed-size buffers. The loader
validates the GS and FS address sequences and checks cross-plan overlaps in
linear time. It memory-maps binary plans only; there is no JSON plan fallback.

Guest entry scopes initialize Bionic TLS without changing Windows FS. Prepared
FS and GS sites use thunks while Windows GS continues to address the TEB.
Guest `RDFSBASE`, `WRFSBASE`, `RDGSBASE`, and `WRGSBASE` instructions are
translated to guest-owned `GuestThreadState` access by the same thunk emitter
used for dynamic publication. WATLS007 records identify these sites and the
loader validates and binds their API helper before applying the source branch.
The plan's admission flag is emitted only after executable-section analysis
completes and is bound to the original ELF digest and the plan payload digest.
`SWAPGS` remains rejected because it has no user-mode guest semantics. Fused
syscall sites use direct-call bridges and standalone
sites retain `ud2` plus VEH dispatch. Startup diagnostics and `winand doctor
--json` report `fs_mode=guest_state_thunks` and `syscall_mode=fused_call+veh`.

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
`.winand-fips.bin` is published. Version 3 (`WAFIPS03`) binds the source ELF
hash, exact linker symbol addresses, original HMAC, and translated HMAC for
the AOT FS and legacy WRFSBASE paths. The translated integrity reference
projects the verified syscall sidecar's UD2 gateways and validated TLS
instruction changes; it no longer includes the runtime-only direct CALL patch
for fused syscalls. The mapped ELF remains the original source image, while
static WUGE translation emits syscall gateways in immutable shadows. Runtime
validates the original and translated HMAC with Windows CNG and updates only
the digest field in a private source-image copy. WAFIPS02 plans used the old
CALL-patched fused-syscall projection and must be regenerated with
`fips-plan`; WAFIPS01 remains readable for legacy plans that used the trap
path.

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

The runtime parses policy-checked WATLS005-WATLS007 plans through a
standalone validated parser. Only WATLS007 can produce execution admission; older plans are rejected at the
admission boundary. Direct CTest coverage includes rejection of legacy plans
and missing API bindings, hashes, source/image binding,
truncation, malformed helper fields, and invalid thunk sizes. The C++ prepared
TLS fixture checks GS access and FS access after a simulated FS reset, and
rejects an invalid fixup. Prepared syscall sidecars use a similarly isolated
parser with direct coverage for fused and empty plans, source/output hashes,
record validation, truncation, and unauthorized changes outside syscall
ranges. The ELF execution fixture checks both the existing syscall rewriting path and prepared
`ud2` dispatch, including rejection of unmodified instructions in prepared
mode. A Windows build, real staged AOSP preparation, and an adapter-owned
ART launch are required to validate integration. No runtime speedup or
successful Activity launch is implied by the format change.

Dynamic publication, AOT preparation, and prepared-plan loading link the same
producer-independent guest-instruction backend. It classifies ordinary
instructions, exact Linux `SYSCALL` sites, software interrupts, system
transitions, and supported FS/GS operations. `INT`, `INT1`/`ICEBP`, `INT3`,
`INTO`, `SYSENTER`, `SYSEXIT`, and `SYSRET` are rejected until their guest
exception or system-call semantics have an adapter;
preparation and dynamic publication emit the same UD2 syscall gateway bytes,
and prepared/static and dynamic TLS paths share the segment classifier and
thunk emitter. Plan validation, syscall-trap registration, full-code admission,
and generation-aware dispatch remain adapter-specific or incomplete, so this
does not yet constitute universal WUGE entry coverage.
