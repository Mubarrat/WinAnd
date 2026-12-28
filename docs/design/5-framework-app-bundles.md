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
manifest and per-image payloads are SHA-256 verified, and images are restored
at deterministic canonical arena bases. Process-local values (host import
addresses, GuestThreadState API helper addresses, the fused-syscall dispatcher
address, and TLS module IDs) are rebound from a recorded fixup table;
everything else is byte-identical to the captured post-relocation image.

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

Each arena is reserved once per process with
`VirtualAlloc(base, arena_size, MEM_RESERVE, PAGE_NOACCESS)`; individual
images commit pages at their canonical offsets. If a canonical base is
unavailable, the affected bundle is rejected and pristine loading takes over
automatically.

## Fixup kinds

Recorded per image at capture and applied at restore:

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

1. **Prepare (parallel):** resolve each image's staged path, verify its
   original-file hash, and materialize its payload.
2. **Construct (serial, manifest order):** allocate at the canonical base,
   copy segments, register TLS (preserving capture order), apply fixups,
   set protections, flush instruction cache, register phdr/image metadata
   (required for CFI owner lookup, exactly as pristine loading does).
3. **Initialize (DFS post-order):** run initializers in pristine graph
   order over the bundle's dependency graph.

Any failure marks the bundle unusable and the caller falls back to pristine
ELF loading; a partially restored image is never published.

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
