# Canonical bundle snapshot & fast restore

This document describes the two-tier canonical snapshot system that replaces
per-launch ELF loading for the staged framework libraries and, conditionally,
for APK native libraries. Current engineering-completeness estimates are 65%
for framework snapshot generation/restoration and 75% for APK native-library
bundling. These are scope estimates, not test-pass rates; the latest AOSP
staging attempt remains blocked by an unsupported indirect ART call.

## Overview

Instead of mapping, relocating, and patching every guest ELF on each launch,
WinAnd captures each image once — after relocation and prepared
FS/GS/syscall patching, before any `DT_INIT_ARRAY` initializer runs — into a
single verifiable bundle file. At launch the bundle is memory-mapped, its
manifest is SHA-256 verified, and images are restored at deterministic
canonical arena bases. Process-local values (host import
addresses, GuestThreadState API helper addresses, the fused-syscall dispatcher
address, and TLS module IDs) are rebound from a recorded fixup table;
everything else is byte-identical to the captured post-relocation image.

After constructing the restored framework images and before running their
ELF constructors, the ART bridge maps the primary
`framework/x86_64/boot.art`, `boot.oat`, and `boot.vdex` and any staged
`boot-*` ART/OAT/VDEX companions as read-only file views. It requests
advisory Windows prefetch and retains the views through VM startup. Missing
or empty primary files fail at the boot-file mapping stage. The views warm
the backing files for ART's own mappings, whose compatibility and image-space
admission checks still apply. The framework snapshot predates ELF
constructors, so process-local initialization still runs at launch.
Restore workers resolve paths and validate metadata concurrently. They
serialize the placeholder split and file-view replacement in the shared
canonical arena.

Two bundles exist:

| Bundle | Where it lives | Built when | Contents |
| --- | --- | --- | --- |
| `framework-bundle.bin` | build cache at `build/winand/winandsys/bin/android/framework-bundle.bin`, copied to staged system tree | captured by `winand_aot_worker` from the validated staged Android image and prepared libraries | ART + framework library graph; image set depends on staged image contents and capture success |
| app bundle (`WINANDAB` section) | host `.exe` overlay between the `WINANDEX` and `WINANDPK` footers | `winand app build` / `winand app install`, only if the package has `lib/x86_64/*.so` | The APK's native libraries |

Pure Java/Kotlin APKs (no `lib/x86_64/*.so`) get no `WINANDAB` app bundle;
the `.exe` contains its ordinary package records plus the small WPK index
extension (with a zero app-bundle offset).

### Indexed executable overlay (WPK v2)

New app builds write a WPK v2 index extension immediately before the package
records. It stores the absolute offset of the optional `WINANDAB` header (zero
means no app bundle). The original WPK v1 footer remains at EOF and its record
span is unchanged, so older runtimes can still read package records and use
their legacy lookup behavior. New readers locate the app bundle and preceding
`WINANDEX` footer directly, without scanning the mapped executable. Existing
WPK v1 files remain readable through the legacy scan-based fallback.
This matters for large APKs: scanning the entire executable touched every
mapped page merely to discover a small footer, inflating startup working-set
residency despite the bundle itself being memory-mapped.

The framework bundle's sidecar `.manifest` uses stable, root-relative input
identifiers (`build/...` and `source/...`) rather than machine-specific
absolute paths. Content hashes and the staged image identity remain part of
the cache key, so relocating a checkout does not invalidate an otherwise
identical capture solely because its drive letter or checkout directory changed.

## Canonical arenas and TLS module IDs

Guest images occupy fixed, disjoint, 64 KiB-aligned virtual arenas:

- Framework: `0x0000020000000000` (`kBundleCanonicalBase`)
- App: `0x0000021000000000` (`kAppBundleCanonicalBase`)

Each image has a frozen canonical offset and a frozen TLS module ID recorded
in the bundle manifest at capture time. Capture loads images in the same
order the runtime loads them (guest unwinder, `libart.so` graph,
`libandroid_runtime.so` graph, then app libraries), serially, so TLS
registration order — and therefore module IDs — match at restore. A uniform
per-bundle TLS delta (derived from the first TLS-bearing image restored) is
applied to `DTPMOD` fixup slots, which tolerates the framework image count
changing across WinAndSys updates (`N` shifts; app IDs remain `N..N+M-1`
relative to the bundle's recorded sequence).

Each arena is reserved once per process as a Windows placeholder range.
Individual image payloads replace subranges at their canonical offsets
with file-backed views. If the required canonical base is unavailable,
the bundle is rejected.

## Fixup kinds

The v10 writer omits same-image guest pointer records when the capture
address equals the canonical restore address. The payload already contains
the final values. Existing v10 files with these records remain readable.
Captures at other addresses retain the adjustment records. Host imports,
TLS module IDs and dispatcher bindings still require launch-time processing.

| Kind | Meaning |
| --- | --- |
| `kHostFunction` | 8-byte host or cross-image import address, re-resolved by symbol name (addend preserved) |
| `kTlsLookup` | Legacy snapshot fixup for pre-v8 loader-emitted TLS thunks; v8 emits TLS thunks only into WUGE shadows |
| `kDispatcher` | 8-byte fused-syscall dispatcher address in the syscall bridge |
| `kGuestPointer` | 8-byte absolute pointer into the same image (RELATIVE/RELR/internal-symbol/PLT-internal writes), adjusted by `restore_base - capture_base` |
| `kTlsModule` | 8-byte `DTPMOD` module ID, adjusted by the bundle TLS delta |

No absolute host pointers are baked into a bundle: every captured pointer to
host code is a fixup slot. WFB1 version 8 bundles use the documented
GuestThreadState lookup helper for translated guest FS/GS code. Older versions
are rejected; regenerate staged framework bundles after upgrading because
they can encode guest segment accesses through Windows static TLS vectors or
the removed inline TEB anchor.

## Bundle format (WFB1 version 10)

64-byte-aligned header (128 bytes), manifest, then 64 KiB-aligned per-image
payloads. The manifest is SHA-256 hashed into the header; payloads point into
the `MapViewOfFile` mapping and are hashed lazily at restore
(`FrameworkBundle::Materialize`), so opening a large bundle stays fast. Every
image also records the SHA-256 of its original staged ELF; restore refuses
(rather than partially applying) an image whose staged file no longer matches
— it falls back to pristine loading for that image.

Version 6 records private executable code ranges derived from local
`STT_FUNC` and `STT_NOTYPE` symbols in the ELF symbol table. These ranges are
kept separate from the exported symbol index and restored with the image so
the static-image WUGE publisher can lazily prepare them through the shared
guest-code translation and dispatch path. Version 7 adds source-bound WUGE
execution admission to each image: the policy version, WATLS format version,
syscall-plan version, executable-coverage flags, source ELF digest, final
executable digest, TLS payload digest, full TLS-plan digest, and syscall-plan digest are serialized
in the manifest. The source digest must equal the bundle's original-image
hash; restore rejects a snapshot without a valid matching admission capability. Ranges outside executable load
segments or overlapping exported functions are excluded. Stripped ELFs may
have no local ranges; that does not imply that their other code entry paths
are covered by WUGE.

## Restore order and initialization

Restoring is eager and ordered, by design:

1. **Prepare:** open and hash-check the manifest, resolve staged paths,
   validate source-bound admission records, and map each prepared payload
   copy-on-write at its canonical address. Eager restore uses the mapped
   payload directly. It skips segment copying and does not rehash staged
   ELFs or the payloads on this path. The capture cache separately records
   and validates the complete bundle digest.
2. **Construct:** register TLS in capture order, rebuild the dependency
   levels, and construct one `elf::Image` per entry in dependency order.
   Each image binds recorded fixups, copies symbol names and builds the
   function/object/TLS lookup indexes, computes page protection runs, and
   registers load ranges, phdrs, precompiled unwind programs, syscall PCs,
   and static WUGE ranges. Bionic copies phdrs into its registry records.
   The eager path flushes the instruction cache for the constructed extent.
3. **Initialize (DFS post-order):** map the boot files for ART startup,
   then run the ELF initializers in pristine dependency order. App capture
   uses framework construct-only mode.

A failed required framework restore rejects the launch. Bundle-backed
construction and process-local initialization are separate costs.

## Proposed WFB1 v11 framework layout

The v11 target is a staged, directly mapped ELF registry. A fixed-layout
header and offline envelope validator are implemented in
`common/include/wfb11.h` and `common/src/wfb11.cpp`. Run
`winand_aot_worker.exe --validate-wfb11 <bundle>` to check the five fixed
slabs, backing extents, protection declarations, top-level table descriptors,
feature dependencies, and file digest. The digest covers the full file,
including the header with the digest field treated as zero. All mapped bytes,
including zero-filled slab tails, must be explicitly backed by the file.
The worker also maps all five slabs at their declared addresses and releases
the views on success or failure. It uses copy-on-write mappings for the two
mutable slabs and read-only mappings for the other three, including the
unadmitted shadow slab. An address collision fails validation.
The data view owner can retain these mappings and borrow the declared
`boot.art` and `boot.oat` ranges from the copy-on-write slab. It rejects
overlapping boot ranges and keeps the backing file open without write
sharing. The views expose bytes only. ART image-space registration remains
part of the restore implementation.
This check does not validate individual records or establish source
provenance, runtime compatibility, or executable admission. The launch
reader recognizes v11 and checks the envelope before creating an executable
section. It rejects invalid files with the validation error and valid
envelopes with an explicit restore support error. `WriteWfb11Slabs` can
serialize five already prepared slabs, assign their aligned backing ranges,
seal the file digest, and publish the validated envelope. It relies on
its caller to prepare the payloads and metadata. Staging and successful
launches still use v10. The v11 capture worker, record consumer, registry,
ART heap restoration, and performance results are pending.

| Section | Staged content | Use at launch |
| --- | --- | --- |
| Header and section directory | A 512-byte little-endian WFB1 v11 header at the start of the metadata view. It contains five fixed-address slab descriptors, feature flags, build and ABI digests, a content digest, and pointers and counts for metadata tables. | Validate the envelope, then validate record contents and process compatibility before admitting views. |
| Mapping runs | File offset, arena offset, length, protection class, and prepared digest for each contiguous run. Distinguish read-only source, copy-on-write data, and immutable executable WUGE shadows. Keep holes reserved and inaccessible. | Reserve the canonical arena and map once per contiguous run with its final protection. |
| Image and dependency tables | Stable image IDs, guest path offsets, canonical ranges, original ELF digests, dependency/lookup scopes, and constructor order. Use offset/count slices into shared tables. | Use a bundle-owned registry view and small mutable state for references and lifecycle. |
| Exports and address lookup | Contiguous symbol records, NUL-terminated string table, and per-image name indexes. Record value as guest-relative address or TLS offset, with symbol kind and size. Build a second interval index for address queries. | Resolve exports from mapped metadata, compare full names on hash matches, and preserve the current first-export and function-before-object rules. |
| Loader and WUGE metadata | Phdr bytes, load intervals, TLS templates, CIE/FDE programs, CFI descriptors, trap/entry indexes, shadow relocation descriptors, and guest-PC maps. | Attach mapped tables under the registry lifetime protocol. Publish a generation only after its live mapping, bindings, and executable shadow have been admitted. |
| Process binding records | Deduplicated provider/symbol/type/addend records plus destination slices; an ordered set of TLS templates and their stable bundle IDs. | Bind host imports and helper slots, allocate live TLS module IDs, and apply any required mutable-slot fixups before publication. |
| ART boot files | Indexed, aligned ranges containing the original ART, OAT, and VDEX files and selected splits. Record guest paths, content digests, and compatibility metadata for the pinned ART build. | Keep these ranges file-backed and let ART admit the image through a range-aware adapter. Publish boot code as executable only after WUGE and ART metadata integration. |

### Layout and binding constraints

- Version the metadata separately from the Windows in-memory structs. A
  `dl_phdr_info` includes live pointers and TLS information. Store phdr bytes
  and offsets, then make the callback record from the active bundle and calling
  thread. Pin the bundle for callbacks, unwinding, and accepted WUGE executions.
- A single file view occupies one contiguous virtual range. Three views are
  possible only for an arena laid out as three compatible contiguous runs.
  Current v10 payloads preserve interleaved ELF segment virtual addresses,
  gaps, and relative displacements. Preserve those relationships in the
  first writer and use as many allocation-granularity-aligned runs as needed.
  Treat a changed layout as a separate linker/translator change with explicit
  proofs for PC-relative references, reachability, and protection boundaries.
- Canonical local pointers and imports proven to resolve to fixed guest
  definitions can be baked, including internal RELATIVE and supported
  RELR relocations. In v10, `kHostFunction` also covers unresolved ELF
  symbols that may bind to other guest libraries. Classify their winning
  provider while staging and preserve the current dependency precedence.
  Keep process-selected providers in the binding list. A fixed-address
  dispatch slot can serve eligible function calls. Host object addresses,
  TLS module IDs, and address-sensitive function relocations need their
  own typed bindings. Keep writes confined to declared mutable ranges.
- Separate source pages from executable shadows. A staged shadow may carry
  immutable code and relative metadata. Host helper entry addresses,
  generation identities, lease state, and registration still belong to
  the live process. Reject unsupported entries instead of exposing source
  bytes as executable.
- The staged `boot.oat` is x86-64 `ET_DYN`. Packing it and `boot.art` only
  changes storage. The ART loader still needs coherent file identity and
  offsets across ART/OAT/VDEX, validation for the matching boot class path and
  collector, and a valid image-space mapping. ART-owned heap state, runtime
  metadata, and entrypoint registration must be established in the process.
  Native ELF constructors can also depend on that process's environment,
  TLS, and resources. A preinitialized snapshot would need a separate,
  verified rebinding contract for each captured effect. WinAnd's Bionic
  `fork` and `clone` currently return `ENOSYS`. A fixed-address data view
  cannot restore process-local kernel objects, native thread state, or
  ART's live runtime registrations into a fresh Windows process.

### Rollout and measurement

First ship mapped export, phdr, unwind, and dependency tables with the
existing per-image address layout. Then separate and measure pure guest
relocations, process bindings, and final-protection mapping runs. Gate
executable shadow slabs on complete admitted coverage for the staged inputs.
Add the ART boot-file range adapter after verifying it with the pinned stock
ART build. Preserve source and artifact digests, validate record references
and non-overlapping runs before making any entry visible, and fail closed on
incompatible or partial outputs.

Use `WINAND_PROFILE_ELF_PHASES=1` and a packaged DAP launch to compare mapping
count, copied segment bytes, protection transitions, fixups by kind, symbol
and phdr allocations, and publication time for the same staged input. Record
construct, native constructors, `JNI_CreateJavaVM`, and first frame
separately in Debug and Release. Test fixed-base collisions, wrong digests,
malformed offsets, exact export-resolution parity, TLS and phdr callbacks,
and ART image admission before assigning a startup time target.

## Build-local framework bundle

The build captures the framework graph after AOSP staging and native
preparation complete. `winand_aot_worker --capture-bundle` writes a temporary
WFB1 v10 file, and CMake validates its header and size before publishing it to
`build/winand/winandsys/bin/android/framework-bundle.bin`. That generated file
is the build cache: Ninja reruns capture when the staged-image stamp, worker,
or capture script changes. CMake copies the cached file into
`build/winand/winandsys/system/framework-bundle.bin` for runtime and app
preparation. Release installation uses that generated staged copy.

The adjacent build-only `.manifest` binds the bundle size and SHA-256 to the
staged image SHA-256, staged build metadata, AOSP preparation generation,
WFB1 format version and hashes of the worker and runtime capture dependencies.
The CMake capture script remains a build dependency but is deliberately absent
from the distributable manifest. A cache hit requires both a matching identity and a
valid bundle digest/header. WFB1 v10 extends the manifest with source-bound
execution admission and requires pristine mapped TLS instruction bytes, so
v7 snapshots containing loader-installed TLS branches are rejected and must
be recaptured before execution. If the image or preparation generation changes,
capture must succeed for the new key before the build can stage or install a
replacement. An older cached artifact is retained only for rollback and is
not accepted as the current generation. These local hashes detect staleness
and corruption; they are not publisher signatures.

No framework snapshot, compressed archive, or cache manifest is stored in the
source tree. The bundle is a build output, not source code. A build that
cannot capture a complete supported bundle fails instead of substituting a
checked-in snapshot. AOSP notices come from the validated staged image and
remain managed by the existing notice-copy step; Release installation includes
the staged `system/etc/NOTICE.xml.gz` alongside the framework bundle.

## Application bundle capture

Capture is driven by `WinAndCaptureBundleV1` in `winand_art_bridge.dll`,
exposed through:

- `winand_aot_worker.exe --capture-bundle <system> <framework-out>
  [app-out <count> <libs...>]` — used by CMake to create the build-local
  framework snapshot. The same command can also produce app snapshots.
- `winand_native_prep.exe capture-bundle ...` — used by `winand app build`
  (which loads the bridge DLL dynamically to avoid a build cycle with the
  unwinder prepared-plan target). App capture runs in app-only mode
  (`framework-out` = `-`): it **restores** the generated staging
  `framework-bundle.bin` and captures only the APK libraries, continuing
  the framework TLS sequence. The framework graph is never recaptured per
  app. If the generated bundle is missing or stale, capture fails with a
  clear error and the package is built without `WINANDAB` (pristine
  loading) instead of silently recapturing. The required runtime files
  (`winand_art_bridge.dll`, `libbionic-win.dll`, `winand_framework.dll`,
  `android/libwinand-unwind.so` + plan) are deployed next to `winand.exe`
  by the `winand_package_tools` target. The staged system root is found via
  `WINAND_SYSTEM_ROOT` or relative layouts; if unavailable, app-bundle
  capture is skipped with a warning and the package uses pristine loading.

## Measured effect

Baseline (pristine, this machine, Breezy Weather cold launch, ELF profiler
`WINAND_PROFILE_ELF=1`): 300 images, map+relocation ≈ 2.19 s, TLS/syscall
translation ≈ 0.14 s, protect+register ≈ 0.03 s.

Bundle restore (293 images including ART's dlopen set captured in observed
first-load order) breaks down as: parallel prepare (hash + materialize)
≈ 0.17–0.24 s, serial construct ≈ 0.5 s (Release) / 1.3–2.3 s (Debug;
parallel construction measured no faster in either — the phdr registry
mutex and per-image instruction-cache flush serialize it), initializer
phase ≈ 0.05 s. Eager restore runs once; a done-flag prevents the
per-`Load` re-scan that previously added ~16 ms to every dlopen during VM
init. Dependency levels are bucketed in one pass before construction rather
than rebuilding each level by rescanning all images (which was quadratic in
image count for deep dependency chains). Segment protections are coalesced into maximal same-protection runs
(one `VirtualProtect` per run, last-range-wins per page) and the eager path
flushes the instruction cache once for the whole arena instead of per image.
Hash-identical staged copies of the same library under different host paths
(bridge copies vs staged system copies) alias a single restored `Image`
via shared ownership, eliminating duplicate pristine loads.

Remaining launch time is dominated by ART-internal work, not the loader:
`JNI_CreateJavaVM` ≈ 0.75–2.0 s, `InitializeMainThread` ≈ 0.9–1.1 s
(including system typeface loading on a parallel worker), and interpreted
activity creation ≈ 1–2 s. Getting total time-to-first-frame under ~1 s
would require changes inside ART/framework startup (for example a warm
AOT cache via `runtime.optimization.mode: "aot"`), not loader work. The
bundle's wins are determinism (fixed guest layout, no per-launch plan
parsing, no runtime translation) and elimination of loose per-library plan
sidecars from the launch path. The `ctest` round-trip test in
`winand_elf_tests` proves restored images are byte/symbol/behavior-identical
to cold loads.

## Remaining work and unsupported behavior

- The framework bundle covers the `libart.so` + `libandroid_runtime.so`
  dependency closure (253 images). Libraries first reached by later lazy
  `dlopen` calls outside that closure load pristinely at arbitrary bases;
  mixing is safe (imports resolve against live addresses) but such images
  get no snapshot benefit.
- Phdr tables not covered by any LOAD segment cannot be registered at
  restore (capture records the in-segment phdr offset when present);
  affected images would fail CFI owner lookup and abort — none of the
  staged framework images have this shape today.
- Framework capture is a Windows build step and requires the staged image,
  prepared libraries, and a successfully built `winand_aot_worker`. Capture or
  WFB1 v10 validation failure stops the prepared build; there is no source-tree
  bundle fallback.
- The bundle is an integrity mechanism (SHA-256 of manifest, payloads, and
  original ELFs), not a signature: it detects corruption and staleness, it
  does not authenticate provenance.

## Direct-mapped WFB1 v10 images

WFB1 v10 stores complete guest-address-layout payloads and maps them into replaceable Windows placeholders with copy-on-write protection. Immutable pages remain file-backed and shareable across processes. Runtime payload materialization, PT_LOAD copying, and staged-ELF hashing are removed; process-specific TLS/import binding, metadata registration, and ELF initializers remain. WFB1 v10 additionally serializes parsed CIE/FDE programs, eliminating runtime `.eh_frame` reconstruction and parsing.
