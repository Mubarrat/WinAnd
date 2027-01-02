# WinAnd roadmap

See the [README](../README.md#project-status) for the concise capability
snapshot. This roadmap separates milestones already reached from current
engineering priorities and longer-term directions.

## Milestones reached

### AOT preparation and runtime loading

AOSP staging defaults to pinned Android 17 Cuttlefish build `17087704` from
`aosp-android-latest-release`, with a CMake override to select another build or
the current branch-latest build; a local image can also be provided. It prepares
verified syscall images and supported FS/GS templates with the native C++ tool
and packed binary plans, including plans for staged framework/APEX `.odex`
ELF files. The persistent content-keyed cache under
`%LOCALAPPDATA%/WinAnd/aosp-cache` survives CMake clean and is shared across
Debug and Release; `WINAND_AOSP_CACHE_DIR` changes its location. Guest `%fs`
accesses covered by the prepared instruction templates use thunks backed by
per-thread guest state; unsupported forms fail preparation. Dynamic absolute
and based/indexed FS register `MOV` loads/stores also use guest-owned state, and
unsupported dynamic forms fail closed instead of aliasing Windows TEB slots.
`arch_prctl` GET/SET operations use guest segment state and advance its
generation. Prepared AOT and load-time static FS/GS thunks call the documented
Windows TLS API helper and bind it through WATLS007, while Windows FS/GS bases
remain unchanged. Older WATLS plans must be regenerated. Fused syscalls use
direct-call bridges, while standalone sites retain VEH dispatch. BoringCrypto
plans include mode-specific integrity hashes. Staging validates the pinned
Android 17 image and captures a canonical WFB1 v11 `framework-bundle.bin` with
`winand_aot_worker`. The generated cache lives under
`build/winand/winandsys/bin/android` and is copied into the staged system tree;
it is not tracked or fetched as a source artifact. The snapshot is restored at
a fixed guest arena with recorded fixups; APK-to-EXE builds embed prepared application-native artifacts and,
when the package has native libraries, a conditional `WINANDAB` app bundle
in a disjoint arena. Packaged startup loads supported x86-64 APK libraries
through the ELF loader, from the app bundle when present. See
[docs/design/5-framework-app-bundles.md](design/5-framework-app-bundles.md). An opt-in WinAndSys first-launch path runs
Android-target `dex2oat64`, publishes a content-keyed ODEX/VDEX cache, and
   defers generation until after the first Activity frame. Compiled ODEX
   installation and execution are not verified with stock ART. JIT startup is
   requested when configured, but the current translator rejects ART GS
   operations and no compiled-method execution is verified. An AOT launch
   rendered a first frame before a later ART access violation, so neither path is
stable end to end. The
gate sets both JIT thresholds
to zero, waits for the first Activity frame, posts a Breezy click, and requires
both Android input dispatch and an app-loader method execution marker. That
marker came from an earlier ART build and does not verify stock compiled-method
execution. In ART's JIT-at-first-use mode,
zero compiles synchronously from the interpreter on first entry to a compilable
method; nonzero thresholds use the normal asynchronous hotness path. The
latest instrumented run reached its first frame in 25.755 seconds with cold
host/runtime caches; an immediate repeat took 8.648 seconds. In the cold run,
framework ELF loading took 8.078 seconds, `JNI_CreateJavaVM` 4.328 seconds,
and parallel system typeface initialization 5.500 seconds. These phase costs
overlap and the instrumented values are diagnostic, not a speed claim. Both
runs used earlier ART artifacts. The end-to-end gate still fails. The earlier
Windows CTest run passed 71/76. The 2026-12-16 full run passed 73/78:
`art_first_frame` timed out, `art_jit_execution` faulted in
`art_quick_alloc_object_resolved_region_tlab+0x9`, `art_aot_first_frame`
faulted before the first frame, and `art_hwui_interaction` faulted in stock
ART before confirming the updated frame. `art_interaction` and
`art_hwui_resize` passed. `binder_services` remains a separate Android 17
WindowSession out-parameter assertion; Binder was not modified. The ART x86-64 adapter now
provides an instruction-only byte count so the translator excludes the
constant/jump-table tail from decoding. The baseline and JIT gates remain open.
`WINAND_ART_VERBOSE_JIT=1` requests ART's verbose JIT logs, but the current
Windows log bridge did not surface compiler VLOG messages in that run.
The latest focused recheck on 2026-12-17 rebuilt the decoder, translator, and
ART bridge after adding PC-relative relocation and correcting the copied
quick-method header field offset. WUGE identity, decoder, and translator tests
passed. The Breezy JIT gate reached publication of 37 methods, then ART's
`GetOatQuickMethodHeader` aborted during stack walking because the shadow PC
is not registered in `JitCodeCache`; the process exited with status 134 before
its first frame. Compiled execution remains unverified.
An opt-in `runtime.optimization.jit_threshold` config sets both ART JIT
thresholds for profiling. The staged boot VDEX aliases
are restored when filesystem extraction omits
Android's symlinks. ART still rejects the image OAT because its read-barrier
state differs from the Windows runtime, and its compiled boot code lacks
WinAnd translation. See the [native translation design](design/1-AOT-Translation.md)
for coverage, hashes, and remaining unsupported instruction forms.

### Interactive software-rendered Android Activity

The packaged Breezy Weather path starts Android 17 x86-64 ART in interpreter
mode, creates app-scoped data directories, initializes the app context, runs
available AndroidX Startup initializers, and resumes the launcher Activity.
The detached software fallback renders a 1008×729 software frame into the
visible Win32 host. `art_first_frame` and `art_interaction` pass; the interaction
test clicks “Add a new location,” opens the search Activity, verifies a changed
software-frame fingerprint, and records a newer Choreographer `doFrame`. The
frame worker and Looper wake worker share a condition variable with different
predicates, so host frame requests and acknowledgements wake all waiters. The
broker does not provide a native Android InputChannel; broader input coverage
and Activity/window lifecycle remain incomplete. Same-process Activity
transitions reuse the attached Window. Software mode uses Bitmap/Canvas and
CPU pixel extraction. With ANGLE staged, GPU mode presents Breezy HWUI through
ANGLE/D3D11 directly into the host swap chain. DevTools first-frame, search click, hover and resize
gates pass with `readbacks=0`; the full Android
WindowManager/Surface/gralloc/BLAST pipeline remains incomplete.

### Per-runtime broker and diagnostics

The lazy out-of-process broker has a tested subset of ServiceManager and Binder
transport, per-runtime isolation, service lookup/registration, synchronous
cross-process transactions, object translation, selected death notifications,
and the SurfaceComposer BitTube FD handoff. It now owns a tested in-memory
`DesktopState` model for task identity, bounds, fullscreen/freeform mode,
focus, visibility, z-order, generations, launch reuse, and process cleanup,
plus a bounded per-client Section/Event channel with mutex-protected queues.
Binder launch/window calls and app task creation/input dispatch are not wired to
these desktop contracts yet. DevTools verifies JDWP connectivity and captures startup
events. Complete Binder semantics, broader Android service coverage, and
reliable window/input lifecycle remain open. See the
[Binder design](design/2-nt-namespace-binder.md) and
[desktop windowing design](design/4-android16-desktop-windowing.md).

### Runtime and startup measurements

Packed TLS plans reduced translation-plan handling from **179.25 s to 25.89 s**
across 296 library loads in one Breezy Weather Debug launch. The ART bridge
maps and relocates independent ELF dependencies in bounded dependency-depth
waves and runs initializers sequentially in dependency order. Earlier Windows
DevTools profiles of the packaged Breezy app mapped 235
framework images across 21 waves in 2.36–2.78 seconds with 16 workers. Full
graph discovery took 134–137 ms, including 15–16 ms reading ELF sources. ART
VM creation took 1.08–1.69 seconds; main-thread/context setup took 0.84–0.99
seconds while system typeface setup took 1.05–1.20 seconds in parallel. APK
class-loader setup took 0.53–0.56 seconds, and launcher setup took 2.38–2.94
seconds, including 1.20–1.72 seconds in Activity `onCreate`.

The DAP timing harness now avoids querying diagnostics for each line in the
large ELF startup log. APK and native-library source preparation, measured at
2.42 seconds in one run, now overlaps ART and framework ELF loading. Three
repeat interpreter launches after this change reached their first frame in
11.09–11.62 seconds, compared with 12.26–12.39 seconds before the overlap.
The Breezy AOT gate measured 10.05 seconds on its cold cache miss and 10.54
seconds with a validated cache hit; cache preflight took 27 ms and 326 ms,
respectively. First-launch ODEX generation completed 108.2 seconds after the
cold first frame, in the background. A recent profile on a heavily loaded
Windows host took 19.99 seconds to first frame: ART and framework ELF loading
took 1.36 and 4.63 seconds, VM creation 2.64 seconds, main-thread setup 1.63
seconds, and app class/lifecycle startup 4.78 seconds. A cached OAT took about
0.8 seconds in the ELF loader even though ART was in `-Xint`; its translation
covered 1.13 million GS/TLS sites in 344 ms. These historical interpreter timings vary with host load.
An exploratory 32-worker profile mapped the framework in 2.70–2.75 seconds,
within the earlier 16-worker range, so the default remains 16.
The ART ELF profile now reports plan validation time from worker start and
per-image creation time separately, avoiding queue wait in the plan timer.
On a 12-core/20-logical-processor Windows host, one-run limits of 8, 12, 20,
and 32 (the last clamped to 20) mapped the framework in 2.29, 2.53, 2.83,
and 2.35 seconds. First-frame results varied from 10.38 to 11.36 seconds,
so this sweep did not establish a better ELF worker default. A parallel-GC
thread sweep (1, 4, 8, and ART's host-sized default) also varied substantially
between runs; the `runtime.loading.gc_threads` override is available for
per-app tuning, and omission preserves ART's default.

A December 11 Debug DAP A/B profile targeted repeated ELF import resolution.
The loader now resolves each undefined dynamic-symbol index once per image
and reuses the result for later relocations. `WINAND_DISABLE_ELF_IMPORT_CACHE=1`
disables this cache only while `WINAND_PROFILE_ELF=1`, to compare the same build.
Across two alternating runs, median framework graph mapping fell from 797 ms
to 656 ms and median framework ELF load fell from 1.00 s to 0.84 s. First-frame
medians fell from 6.50 s to 6.21 s, but individual runs varied enough that this
total-startup difference is inconclusive. These are two-run measurements, not
a stable benchmark. ART remains in `-Xint`, and startup is still far from a
split second.

Boot VDEX aliases omitted by EROFS extraction are now restored from the
matching parent files, including when the extracted tree is restored from
cache. The regression check passes. Two repaired-image AOT gates measured
first frames at 14.71/15.34 s and 7.32/16.67 s for cache-generation and
cache-hit launches. Background generation took 210 and 115 seconds; cache-hit
verification finished 862 and 279 ms after the first frame. The run-to-run
spread shows no established speedup. Guest `dex2oat64` finds the boot image but
rejects the OAT because its read-barrier state differs from the Windows ART
runtime, then falls back to imageless compilation. The mismatch is consistent
with the AOSP image using userfaultfd-based CMC while WinAnd selects CC with
read barriers on Windows; the next compatibility target is a boot image built
for that GC mode.

## Current priorities

1. **Replace the detached input fallback with Android window/input contracts.**
   The full Windows Debug CTest run on 2026-12-16 passed
   73/78; the software `art_interaction` gate records a newer Choreographer
   `doFrame` after opening SearchActivity.
   The broker now has an independently tested desktop Section/Event channel
   and task/window state model, but the framework calls are not wired into it.
   Input still dispatches directly to DecorView because the broker's
   WindowSession lacks a native InputChannel and compositor-backed
   SurfaceControl/BLASTBufferQueue. Implement those contracts before claiming
   normal attached ViewRootImpl input and rendering.
2. **Complete Android's production surface contract.** Breezy HWUI now runs
   through ANGLE/D3D11 into a client-buffer EGL surface wrapping host swap-chain
   buffer zero. The first-frame and resize tests pass with zero readbacks, and
   software fallback remains available. This host-backed bridge does not yet
   implement Android `ANativeWindow`, gralloc, BufferQueue, SurfaceControl, or
   BLAST producer contracts; add those to enable normal attached
   ViewRootImpl/WindowManager rendering. SurfaceComposer returns client and
   limited layer Binder identities, but WindowSession still supplies no
   SurfaceControl or GraphicBufferProducer.
3. **Complete Android's window contract.** Replace the one-Window Activity
   transition workaround with correct WindowManager/Surface lifecycle support.
   The existing window route lacks an Android InputChannel.
4. **Finish runtime-owned first-launch ODEX support.** Runtime configuration,
   stable APK persistence, the content-addressed cache, the Android-target
   `dex2oat64` worker, native TLS/syscall planning, interpreter fallback, cache
   reuse, and interpreter-mode cache validation are connected. On AOT launches,
   Breezy reaches its first frame before cache verification or ODEX generation
   starts; artifacts remain in the content-addressed cache and OAT is not
   mapped while ART is forced to `-Xint`. The Windows DAP gate covers that
   two-launch sequence. Ordered code-bearing split APKs and matching
   class-loader context are implemented
   and unit-tested; the end-to-end gate still uses a single APK. The compiler
   and cache path is opt-in. Patched ART can execute cached app ODEX while
   keeping the platform interpreted. See the [AOT design](design/1-AOT-Translation.md).
5. **Reduce cold startup time.** With APK/native source staging overlapped with
   ART/framework loading, three interpreter DAP runs reached their first frame
   in 11.09–11.62 seconds; the opt-in AOT gate measured 10.05 seconds cold and
   10.54 seconds warm. Framework mapping remains about 3 seconds, VM creation
   1–2 seconds, and Activity setup several more seconds. First-launch ODEX
   compilation does not block the frame. A configurable
   `runtime.loading.elf_workers` setting bounds mapping concurrency; testing
   32 workers did not improve the framework mapping time over the default 16.
   Reaching a split-second launch requires reusing initialized runtime state
   and reducing framework/lifecycle work. Enabling JIT alone is not a
   cold-start fix and remains blocked on boot-image and generated-code
   translation.
6. **Use stock ART for WUGE integration.** ART is staged from the pinned
   Android system image. WinAnd no longer builds or patches ART from source;
   the former ART patch files, scripts, and ART-specific workflows are
   removed. An optional externally built stock ART artifact set remains
   supported through `WINAND_UNPATCHED_ART_DIR` and is validated by CMake.
   Stock ART JIT publication, GS translation, metadata, and safe reclamation
   remain incomplete, so JIT is not supported. See the
   [AOT design](design/1-AOT-Translation.md) for artifact requirements and
   current limitations.
7. **Expand compatibility from observed app needs.** Add Binder services,
   framework behavior, input, storage, and rendering APIs as compatibility
   tests expose requirements. Current service handlers and framework behavior
   are partial, not a complete Android system server.

## Longer-term roadmap

### Universal dynamic-code execution (WUGE)

Framework and app snapshot capture and restore use the WFB1 v11 envelope
with indexed image records and file-backed copy-on-write payloads.
`winand_aot_worker --validate-wfb11` checks the envelope, digest, and
declared Windows mappings. A fully mapped runtime registry, staged
executable-shadow admission, and ART boot-image and heap restoration
remain open. See the [framework bundle design](design/5-framework-app-bundles.md#remaining-v11-architecture).

The ART bridge prefetches read-only views of the staged x86-64 boot ART,
OAT, and VDEX files after framework image construction and before ELF
constructors run.
ART's image loader still owns boot-image admission and compiled boot-method
execution remains unverified.

**WUGE-005 bundle binding check (2026-12-31):** WFB1 capture and restore
reject process fixups outside writable data, including slots sharing a
page with declared guest code. The full Windows clang-cl/Ninja build
with AOSP staging passed, and the rebuilt worker validated the staged
framework bundle. Focused CTest: 3 passed, 0 failed (bundle round-trip,
capture cache, and AOT worker smoke). Static ELF source mappings can
still be executable; this does not complete WUGE-005.

**Full Windows CTest before and after the ELF CFI change (2026-12-31):
77 passed, 13 failed or timed out in each 90-test run.** All seven configured Breezy Weather DevTools ART gates
failed or timed out. The JIT-at-first-use and AOT first-frame configurations
both encountered the pre-VM ART JIT admission guard. The plain first-frame
test timed out at 180 seconds. No JIT-enabled target reached a first frame,
so the JIT sizing stress run could not be verified.

**WUGE-009 ELF CFI check (2026-12-31):** Bionic now dispatches ELF
`__cfi_check` through a generation lease and aborts on failed admission.
The Windows regression executes the check from a shadow with read-only
guest source and verifies call-depth cleanup. Full clang-cl/Ninja with
AOSP staging passed; focused CTest: 4 passed, 0 failed (native import/CFI,
translator, bundle round-trip, and AOT worker smoke). ART quick entrypoints
and other unaudited entry paths remain open.

**Pre-boot launcher reuse (2026-12-31):** With a staged Windows
clang-cl/Ninja build, the packaged Breezy Weather relaunch reused the
existing broker task and exited with code 0 in about 0.30 seconds. The
second process did not open the guest bundles or create a window. The
existing window was visible under the earlier reveal policy (1008 x 729 client area); foreground activation
was attempted but did not change the foreground window in this run.
Focused CTest: 4 passed, 0 failed. This path does not deliver a Binder
Intent and did not add WUGE invariant coverage. All 15 conformance
estimates are unchanged; their arithmetic mean is **47.50%**.

**WUGE Windows regression run (2027-01-02):** The Windows clang-cl build
and eight focused CTest gates passed: ELF execution, stripped code ranges,
process entry, guest translator, native import dispatch, native preparation,
framework bundle round-trip, and Bionic JIT identity. These results do not
verify packaged ART execution or change the WUGE conformance estimates.

**WUGE syscall gateway (2027-01-02):** The Windows clang-cl build and
the full Bionic CTest gate passed (1/1). The libc wrapper and raw x86-64
syscall now share process-private expedited `membarrier` support. Query
reports only supported commands; an unregistered call, invalid flags,
and the unsupported sync-core variant fail with guest errno. This
does not establish ART startup or change the WUGE conformance estimates.

**Static source range validation (2027-01-02):** The Windows clang-cl build
and focused CTest gates passed for ELF execution, stripped ELF code ranges,
and the guest translator (3/3). Static cache hits validate the registered
source extent; misses use the common decoder without trimming undecodable
trailing bytes. The new fixture rejects a valid RET followed by a truncated
instruction. Making the existing callback fixture's source non-executable
caused a Windows access violation in CTest and remains unresolved. This
does not close WUGE-005 or change the conformance estimates.

WUGE is estimated at 47.50% across its 15 architecture invariants. The Windows
`winand_runtime.guest_process_start` gate passes (1/1), verifying the Android
ELF process-entry fixture reaches its expected guest status through the
generation-aware entry path. This is a focused process-entry milestone, not
universal WUGE conformance. The Windows `winand_runtime.art_vm_session`
gate also passes (1/1) after rebuilding with clang-cl, covering host/native
callback dispatch and `DestroyJavaVM` lifecycle routing. The full 90-test
baseline completed with 76/90 passing; 14 tests failed or timed out, and that
suite has since been rerun (see the 2026-12-31 results above). WinAnd assigns
process-local identities to shared disk/memfd views and ashmem descriptor
aliases, tracks code-range generations, snapshots code through its publication API, stores
translated RX shadows, and exposes lease-based entry helpers. The
decoder/translator supports selected x86-64 instruction forms and fails closed
on unsupported forms. These facilities do
not yet form the architecture's universal execution path: static ELF entries,
ART quick entries, and most guest entrypoints do not resolve through one
generation-aware dispatcher. Dynamic near CALL/RET sites now emit
generation-aware dispatch gates, including GS-based indirect CALL resolution.
Dynamic indirect JMP dispatch resolves verified entries in the active shadow
or transfers the active call-frame lease to a verified published target
generation. The transfer enters the target before releasing the old lease and
preserves the existing guest return PC. Windows execution coverage verifies a
published indirect jump across two code objects returns through the original
root frame. AOT control-flow plan integration, cross-generation conditional
branches, and exception unwinding remain open.
Writable aliases are not
completely observed, and leases do not cover every execution or return path.
Registered static ELF callback functions are translated once into the common
published-shadow registry and invoked under a generation-aware execution
lease; the callback registry pins the owning image. The callback adapter now
uses the nested call-scope API, and the Windows translator regression verifies
its dispatch and guest-visible result. Static function symbols now carry a
typed lazy-preparer callback so a lease request can publish their shadow
through the common translator; focused Windows ELF execution and translator
tests pass. Process entry and initializers still bypass the dispatcher.
Unsupported instructions and unregistered hidden callbacks fail closed.
Indirect JMP can transfer between verified published generations, but
registered symbol ranges do not cover every hidden entry or direct
cross-generation branch, so the universal dispatcher remains incomplete.
The lease API also exposes a nested call scope that resolves and enters a
registered target, keeping its shadow pinned until the paired end call. A
guest CALL/RET lease protocol records the guest return PC, validates and maps
that PC in the caller's retained generation, and releases the callee only
after resolving the caller shadow PC. Dynamic CALL/RET gates now use this
protocol. Windows regressions cover GS-based indirect CALL, nested entry across
separate caller and callee code objects, wrong-return rejection, caller-PC
resolution, and invalidation while a nested call is active. Dynamic indirect
JMP now transfers the active lease across published generations while
preserving the guest return frame. Android exception unwinding, AOT plan
integration, and cross-generation conditional branches remain uncovered.
Bionic thread exit drains abandoned call scopes after thread destructors and key callbacks.

Regular-file mutations through Bionic VFS now invalidate published code for
matching mapped file objects before `write`, `pwrite`, `sendfile`,
`ftruncate`, EOF-extending `fallocate`, or `open(O_TRUNC)`. Invalidation closes
new-entry admission before the mutation. A dormant lease cannot enter a
retired generation, while an already admitted execution may finish on its
immutable shadow. Windows regressions cover `pwrite`, `sendfile`, `write`, and
`ftruncate` invalidation with a dormant lease. Host-side writes and other
producers remain outside this observation boundary, so WUGE-007 remains
partial.

The Bionic `mmap`/`mprotect` layer now keeps guest executable source mappings
host non-executable, records guest-requested protection separately, and
requires a translator before granting guest execute permission. Publication
seals writable aliases before snapshotting; published source pages remain
non-executable after invalidation. This boundary does not cover the custom
static ELF loader or every other mapping producer, so it is not a universal
execution guarantee.

The experimental stock ART `JitMemoryRegion::CommitCode` detour has been
removed. It returned an out-of-cache shadow entry without registering that
code or its guest-PC/stack-map metadata with ART; ART's stack walker rejected
the shadow PC. A publication hook alone did not meet WUGE. No ART publication
adapter is active. If ART JIT is requested, startup now fails explicitly until
the required dispatcher, metadata, invalidation, and reclamation integrations
exist. Compiled ART-method execution is not supported or verified.

The shared instruction backend classifies ordinary instructions, exact Linux
`SYSCALL` instructions, the one-byte `INT3` breakpoint, and supported FS/GS
operations. A Windows breakpoint exception from a registered guest shadow is
delivered as guest `SIGTRAP`; Linux `INT 0x80`, `INT1`/`ICEBP`, `INTO`, and
unadapted system transitions (`SYSENTER`, `SYSEXIT`, and `SYSRET`) remain
rejected. AOT preparation and dynamic publication share UD2 syscall-site
emission; prepared and legacy ELF TLS records share their segment classifier
and emitter. Native syscall preparation now decodes only syscall and system
transition candidates, preserving the separate TLS scan's Nterp recovery.
This still does not provide whole-code admission or ART integration. Dynamic
indirect CALL and same/cross-generation indirect JMP dispatch are
generation-aware, but the AOT prepared plan does not encode control-flow gates.
Full AOSP staging fails closed at `libart.so:0x22c9e1` when the TLS planner
encounters an ART GS-relative indirect CALL; the instruction cannot be treated
as a TLS load or skipped.

The next implementation work follows WUGE's required invariants:

1. Make guest memory the authority for executable backing identity and every
   write through every alias; invalidate affected generations before writes.
2. Complete the common translator and route every guest-controlled entrypoint
   through a current-generation dispatcher; never execute untranslated guest
   bytes directly.
3. Make publication atomic across stable snapshots, translations, metadata,
   registry state, and dispatch visibility. Reject publication when any required
   metadata or instruction boundary cannot be established.
4. Extend execution leases across calls, returns, exceptions, callbacks,
   cross-generation links, and invalidation so code is reclaimed only when no
   path can reach it.
5. Integrate ART only when its producer synchronization, quick-entry dispatch,
   CodeInfo/stack maps, guest-PC reconstruction, exceptions, GC safepoints,
   deoptimization, code reuse, and writable aliases all satisfy those same
   WUGE contracts.
6. Verify concurrent publication, alias writes, invalidation, address reuse,
   cross-generation control flow, leases, exceptions, and ART metadata on
   Windows. Do not treat translator unit tests or hook installation as proof
   of JIT safety.
### Windows desktop integration

WinAnd is intended to provide more than a Windows window containing an Android application. Its long-term desktop integration goal is to make Android applications behave naturally within the Windows environment while retaining their Android application semantics.

The runtime should translate Android application behavior into appropriate Windows interactions rather than introducing unnecessary artificial behavior associated with traditional virtual machines.

### Native application windows

Android applications are intended to appear in independent Windows-native windows.

**First-frame window reveal (2026-12-31):** The Win32 host stays hidden
during startup and is shown only after successful frame presentation and
DirectComposition commit. It then requests foreground activation. The
Windows clang-cl/Ninja build with AOSP staging passed. Focused CTest:
6 passed, 0 failed, including software and DirectComposition regressions
that check the first committed frame reveals the host with non-zero
client bounds. No WUGE estimate changed.
The packaged Breezy Weather first-frame gate has not passed.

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

The host routes up to 16 simultaneous touch contacts into Android
MotionEvents. Mapping tests cover pointer ID reuse, action indices and
cancellation. Physical touchscreen testing remains outstanding.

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

Changes should be saved immediately to the app's `.winand.jsonc` configuration while preserving its comments and existing formatting, without requiring the user to manually edit configuration files.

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

### Android application diagnostics and Developer Tools

The headless adapter captures packaged launches over DAP and exposes structured startup events to clients. VS Code can start diagnostic launches through the local extension. The adapter supports native instruction stepping, disassembly, and one-shot source breakpoints. An opt-in ART socket agent returned a JDWP 1.8 version reply in a Breezy Weather launch. The DevTools guide records the current LLDB, DEX, and Java debugging support and distinguishes protocol coverage from Windows ART integration tests. Coordinated mixed Java/native debugging, a loopback HTTP API, and a future GUI remain planned. The previous workbench is archived. [Developer Tools setup and protocol](../devtools/README.md).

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

The diagnostic UI runs in its own process. The current workbench and proposed runtime connection use these layers.

| Layer | Potential technology |
| --- | --- |
| Runtime and instrumentation | C++ |
| Diagnostic interface | Stable C ABI |
| Communication | IPC |
| User interface | C++/WinRT with a WinUI 3 window |

The headless adapter and workbench use the same capture reader.

The architecture should also support selective instrumentation so that diagnostic features do not impose unnecessary overhead when they are not being used.

Potential optimization techniques include buffered asynchronous events, compact records, selective tracing, sampling, and on-demand disassembly.

The actual performance impact of each diagnostic feature must be measured rather than assumed to be negligible.

### WinAnd Task Manager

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

### Android framework and application services

Completing ART initialization is only one part of Android compatibility.

Applications also depend on Android framework APIs and services.

WinAnd creates the per-runtime identity namespace lazily when guest code opens
a Binder device. This starts or attaches to the per-runtime `winandsys.exe`
broker and verifies its readiness record. The broker now implements a tested
subset of ServiceManager registration and lookup, service-notification
registration and callback delivery, `isDeclared`, Android 17 kernel Parcel and
typed `Service` return encoding, cross-process synchronous transactions, Binder
object translation, and death notifications. Built-in service implementations
are split into nested service files and use the C++20 AIDL dispatch engine for
typed methods and validated raw fallbacks. A compile-time service registry
selects built-in reply handlers, and shared consteval Binder command
definitions keep ioctl layouts and command payload sizes consistent between
the broker and Bionic client. They cover a partial
`IDisplayManager`, `ILocaleManager`, `ISensorServer`, and `IActivityManager`
subsets, notification channel operations, and existing PackageManager,
ActivityTaskManager, ActivityClientController, JobScheduler, and Connectivity
subsets. `ILocaleManager` returns empty app-specific locales and the Windows
user's system locale; locale writes are not persisted. Binder FD support
currently handles the SurfaceComposer BitTube
transfer; complete driver reference accounting and most remaining ServiceManager
methods remain. A DevTools Breezy Weather launch has created Android's system and app
`ContextImpl` objects; `LoadedApk` uses the APK class loader and the app
component factory hook. The versioned ashmem path succeeds, and the broker
answers notification channel deletion and creation transactions. Android
linker namespace APIs now route through the runtime backend, including from
ART worker threads. The runtime now binds its directly created JavaVM into the
exported AOSP `AndroidRuntime::mJavaVM` slot; the previous null dereference in
`NativeDisplayEventReceiver` cleanup no longer reproduces. The broker has a
tested SurfaceComposer connection and socket-record channel implementation.
Its BitTube FD objects use the AOSP `BINDER_TYPE_FD` value, and the
`stealReceiveChannel` reply includes the non-null Parcelable marker before the
FD objects. `winandsys.runtime_namespace` verifies their offsets, import, and
VSync socket delivery. With a writable `WINAND_DATA` mount, the DevTools DAP
`app.frame.rendered` check passes for packaged Breezy Weather after the
runtime-thread handoff. The software first-frame and interaction gates pass;
the direct HWUI first-frame and resize gates also pass. AndroidX Startup skips the optional
`ProcessLifecycleInitializer` when provider discovery is unavailable and
completes four other initializers. A DevTools launch creates and resumes
Breezy Weather's launcher Activity, renders a 1008x729 software frame, and
uploads it to the visible Win32 host window. The fallback reads Bitmap pixels
into CPU memory and uploads them to D3D. It does not implement a real Android
`WindowManager`/`Surface` pipeline. Permission-dialog
attachment still encounters a display-listener `DeadSystemException`. Direct
GPU rendering uses an EGL client-buffer surface over the host swap-chain
buffer, with zero CPU readbacks; Android's native `ANativeWindow`, gralloc,
BufferQueue, and BLAST producer contracts remain unimplemented. ART startup, main-Looper
pumping, input dispatch, and software drawing run on a dedicated Android
runtime thread. The host queues Win32 input and frame requests, then borrows
the renderer's persistent software pixel buffer until the window thread
uploads or drops it. The runtime waits for this acknowledgement before
rendering again, removing one full-frame host copy; swap-chain upload and
presentation still run on the window thread.
The V2 path pumps the main Looper from the synthetic display-vsync source and
requests an immediate software frame after input instead of using the legacy
16 ms timer. Win32 pointer, wheel, key, character, and IME events become
Android event objects. The detached software fallback dispatches the verified
Breezy click directly to DecorView and presents the location search screen;
native Android InputChannel and ViewRootImpl input-stage delivery remain
unimplemented. Same-process
Activity transitions reuse one attached Window;
general Activity lifecycle and complete window services remain incomplete.
See the [NT namespace and Binder design](design/2-nt-namespace-binder.md).

The native host prepares its app HWND and DirectComposition resources while
hidden during ART startup. It no longer paints the packaged `roundIcon` as a
centered splash or fades the first Activity frame over it. The host shows the
window after presenting that first frame. The Android icon remains in the
normal window/taskbar icon slots. DirectComposition initialization overlaps ART
startup, and the worker waits for a surface before requesting a frame. During package startup,
the host uses cw32's `WndImpl`/`MsgTraits`, window, message-loop, input-state,
shell/icon, version, multimedia, and COM facades; the old framework-local
window/menu/message-trait wrappers are removed. Graphics and specialized
monitor, pointer-info, mouse-leave, and IME calls remain direct SDK boundaries.
all syscall plans from the same APK share one source hash calculation and
still check their individual expected hashes. ART
uses the interpreter by default. Patched ART can enable app JIT and execute
verified app ODEX on a cache hit. Startup diagnostics split app preparation into
typefaces, class-loader setup, Application binding and callbacks, AndroidX
initialization, and Activity lifecycle calls. In a recent Debug DevTools
launch, `LoadLauncherClass` took 2.55 seconds: Activity.onCreate took 1.28
seconds, resume took 0.39 seconds, Application.onCreate took 0.13 seconds, and
APK class-loader setup took 0.55 seconds. The complete first-frame test took
13.8 seconds, so substantial work remains outside those launcher milestones.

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

The Breezy Weather first-frame path is the current compatibility proof point.
Next, broaden the same startup, interaction, and rendering checks to additional
apps, including offline apps that do not immediately depend on remote services
or Google Play.

### Graphics and media integration

The current Windows runtime provides Win32 window, DirectComposition, and D3D
swap-chain infrastructure. Rendering defaults to GPU per app, with software
selected when GPU rendering is unavailable or disabled by setting
`graphics.renderer` to `"software"` in the app's JSONC config. The repository
pins ANGLE chromium_7258#3 and can optionally stage its x64 runtime DLLs; a
typed EGL/GLES subset is connected to the ART relocation resolver and passes
guest-ELF probes. GPU mode renders Breezy HWUI into an EGL client-buffer surface
wrapping the composition swap-chain buffer. DevTools first-frame, search click, hover and resize
gates pass with no CPU readback or upload. The software fallback remains
Bitmap based and uses a CPU upload. This bridge is not Android's full
`ANativeWindow`, gralloc, BufferQueue, SurfaceControl, or BLAST implementation,
which is still needed for normal attached Android window rendering.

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

### Application identity and desktop integration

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

### Compatibility profiles and device configuration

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

### Project scope

WinAnd packages existing Android binaries for local Windows use. Android packages keep their compiled code and remain in Android formats inside the EXE.

The project does not transpile Android source into a Windows app or produce a replacement artifact for Google Play.

The runtime design implements the Android APIs apps need on Windows, with phone hardware stacks and a full Android system environment outside its scope.

Google Play Store, Google Mobile Services, and microG compatibility are unverified.

WinAnd does not currently claim compatibility with arbitrary Android applications. Compatibility depends on the Android APIs, native libraries, framework services, and platform behavior required by each application.
