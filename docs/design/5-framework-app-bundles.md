# Canonical bundle snapshot & fast restore

This document describes the two-tier canonical snapshot system that replaces
per-launch ELF loading for the staged framework libraries and, conditionally,
for APK native libraries. It records what is **implemented**, what is
**partial**, and what is **not supported**.

## Overview

Instead of mapping, relocating, and patching every guest ELF on each launch,
WinAnd captures each image once — after relocation and prepared
FS/GS/syscall patching, before any `DT_INIT_ARRAY` initializer runs — into a
single verifiable bundle file. At launch the bundle is memory-mapped, its
manifest and per-image payloads are SHA-256 verified, and images are restored
at deterministic canonical arena bases. Process-local values (host import
addresses, Windows TLS index/slot displacements, the fused-syscall
dispatcher address, TLS module IDs, VEH trap registrations) are rebound from
a recorded fixup table; everything else is byte-identical to the captured
post-relocation image.

Two bundles exist:

| Bundle | Where it lives | Built when | Contents |
| --- | --- | --- | --- |
| `framework-bundle.bin` | staged system tree (`system/framework-bundle.bin`) | AOSP staging (`aosp_prebuilts` target) | ART + framework library graph (253 images at the time of writing) |
| app bundle (`WINANDAB` section) | host `.exe` overlay between the `WINANDEX` and `WINANDPK` footers | `winand app build` / `winand app install`, only if the package has `lib/x86_64/*.so` | The APK's native libraries |

Pure Java/Kotlin APKs (no `lib/x86_64/*.so`) get no app bundle; the `.exe`
keeps only the `WINANDPK` records, exactly as before.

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
| `kTlsIndex` | 4-byte Windows TLS index displacement in prepared FS/GS thunks, rebound from the live static TLS layout |
| `kTlsSlot` | 4-byte Windows TLS slot displacement (plus the captured FS extra), rebound likewise |
| `kDispatcher` | 8-byte fused-syscall dispatcher address in the syscall bridge |
| `kGuestPointer` | 8-byte absolute pointer into the same image (RELATIVE/RELR/internal-symbol/PLT-internal writes), adjusted by `restore_base - capture_base` |
| `kTlsModule` | 8-byte `DTPMOD` module ID, adjusted by the bundle TLS delta |

No absolute host pointers are baked into a bundle: every captured pointer to
host code is a fixup slot. Windows `_tls_index` values are never frozen —
only the layout *offsets* of the thunk fields are, and displacements are
rebound per process from `winand_guest_gs_static_tls_layout()` /
`winand_guest_fs_static_tls_layout()`, so no main-executable `_tls_index == 0`
assumption is required.

## Bundle format (WFB1 version 2)

64-byte-aligned header (128 bytes), manifest, then 64 KiB-aligned per-image
payloads. The manifest is SHA-256 hashed into the header; payloads point into
the `MapViewOfFile` mapping and are hashed lazily at restore
(`FrameworkBundle::Materialize`), so opening a large bundle stays fast. Every
image also records the SHA-256 of its original staged ELF; restore refuses
(rather than partially applying) an image whose staged file no longer matches
— it falls back to pristine loading for that image.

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

## Capture

Capture is driven by `WinAndCaptureBundleV1` in `winand_art_bridge.dll`,
exposed through:

- `winand_aot_worker.exe --capture-bundle <system> <framework-out>
  [app-out <count> <libs...>]` — used by CMake staging to regenerate
  `system/framework-bundle.bin` whenever the staged system refreshes.
- `winand_native_prep.exe capture-bundle ...` — used by `winand app build`
  (which loads the bridge DLL dynamically to avoid a build cycle with the
  unwinder prepared-plan target). The required runtime files
  (`winand_art_bridge.dll`, `libbionic-win.dll`, `winand_framework.dll`,
  `android/libwinand-unwind.so` + plan) are deployed next to `winand.exe`
  by the `winand_package_tools` target. The staged system root is found via
  `WINAND_SYSTEM_ROOT` or relative layouts; if unavailable, app-bundle
  capture is skipped with a warning and the package uses pristine loading.

## Measured effect

Baseline (pristine, this machine, Breezy Weather cold launch, ELF profiler
`WINAND_PROFILE_ELF=1`): 300 images, map+relocation ≈ 2.19 s, TLS/syscall
translation ≈ 0.14 s, protect+register ≈ 0.03 s.

With the framework bundle, per-launch ELF work is replaced by
hash-verify + memcpy restore. Wall-clock time-to-first-frame on the same
machine is comparable to pristine (pristine already parallelizes mapping
across workers; restore parallelizes verification): the bundle's win is
determinism (fixed guest layout, no per-launch plan parsing, no runtime
translation) and the elimination of loose per-library plan sidecars from the
launch path, rather than a large constant-factor speedup. The `ctest`
round-trip test in `winand_elf_tests` proves restored images are
byte/symbol/behavior-identical to cold loads.

## Limitations (partial / not supported)

- The framework bundle covers the `libart.so` + `libandroid_runtime.so`
  dependency closure (253 images). Libraries first reached by later lazy
  `dlopen` calls outside that closure load pristinely at arbitrary bases;
  mixing is safe (imports resolve against live addresses) but such images
  get no snapshot benefit.
- Phdr tables not covered by any LOAD segment cannot be registered at
  restore (capture records the in-segment phdr offset when present);
  affected images would fail CFI owner lookup and abort — none of the
  staged framework images have this shape today.
- Capture must run on a machine with the staged system available; it is not
  distributed as a prebuilt artifact beyond the staging output.
- The bundle is an integrity mechanism (SHA-256 of manifest, payloads, and
  original ELFs), not a signature: it detects corruption and staleness, it
  does not authenticate provenance.
