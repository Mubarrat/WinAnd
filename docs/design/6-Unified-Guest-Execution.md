# 6. Unified Guest Execution (WUGE)

WUGE's external goal is coherent execution of all supported Android x86-64
guest code, including code generated or modified at runtime. The current
implementation is a partial foundation: static ELF translation covers
documented forms, while dynamic publication and translation cover a narrow
subset and depend on a transitional patched-ART hook. The ART metadata adapter
and generation-aware entry dispatcher remain planned work. Stock ART JIT and
boot-image code execution are not yet verified capabilities.

WinAnd runs Android x86-64 code natively inside a Windows process. The guest
expects Linux/Bionic thread state: an FS base pointing at the Bionic TCB, a GS
base for ART's thread pointer, and Linux syscalls. Windows owns the real
thread state: the TEB (addressed via GS), its own TLS, and the Windows syscall
path. The two must never be confused.

This document describes the Unified Guest Execution architecture that separates
them cleanly. It supersedes the ad-hoc mechanisms described in
[1-AOT-Translation.md](./1-AOT-Translation.md) where they overlap; the older
document remains the record of the current FS/GS thunk formats until the
migration below completes.

## Principles

1. **Windows owns host thread state.** Guest execution never changes the
   hardware FS or GS base, never borrows the TEB, and never executes a guest
   `SYSCALL` instruction on the host CPU.
2. **WinAnd owns guest thread state.** Android FS/GS bases, the Bionic TCB and
   DTV, and guest execution state live in a per-thread `GuestThreadState`
   allocated by WinAnd.
3. **One translation backend handles all guest code**, regardless of origin
   (framework ELF, APK native libraries, AOT-prepared OAT, ART JIT output).
   AOT preparation and runtime translation share the same thunk templates.
4. **VEH is exceptional.** It recovers residual hardware-FS faults during the
   transition and reports unrecovered faults; it never performs normal
   translation. Its ideal steady-state count is zero.

## Guest thread state and the TEB anchor

```text
Windows thread
  GS -> TEB
          |
          +-- Windows TLS slot (one TlsAlloc index)
                  |
                  +-- GuestThreadState*
                        guest_fs_base, guest_gs_base
                        segment generations
                        Bionic TCB pointer, DTV pointer
                        guest R15 (logical), register/syscall state
```

`GuestThreadState` is found through a single Windows TLS index allocated with
`TlsAlloc`. Lookup paths, in order of preference:

| Path | Mechanism | Role |
| --- | --- | --- |
| Documented baseline | `TlsGetValue` (or `TlsGetValue2` where available) | Always correct |
| Verified fast path | `GS:[0x1480 + index*8]` | Only when the index is in the inline range **and** a runtime probe proves the direct read matches `TlsGetValue` byte-for-byte, and only on Windows builds explicitly validated at runtime |
| Trace-cached | Translator-selected scratch register | Amortizes lookup across a trace |

The raw TEB offset is an implementation detail of the current Windows build,
not an ABI. The probe in libbionic-win validates it before use and falls back
to the documented API otherwise. Index values at or beyond the 64 inline slots
(and expansion slots generally) always use the API path.

The Bionic TLS layout itself is unchanged: slot 0 is the TLS self pointer,
slot 1 the thread ID, slot 5 the stack guard, slot 7 the ART thread pointer
slot, slot 8 the DTV, slot 9 Bionic TLS state, slot 10 the native-bridge
guest-state slot, slot 11 WinAnd's emulated ART GS base. Guest FS accesses
resolve against `GuestThreadState::guest_fs_base`; guest GS accesses against
`guest_gs_base` (mirrored into slot 11 while existing thunks still read it).

## FS/GS virtualization

Guest segment bases are ordinary values in guest-owned memory. Translation
turns a guest segment-relative operand into a host operand computed from the
guest base:

- `mov reg, fs:[disp]` becomes a load through the guest FS base obtained from
  the TEB-anchored context (the Bionic invariant `fs:0 == guest_fs_base` also
  allows the self-pointer load to materialize the base directly).
- General forms (`fs:[rbx+rcx*4+disp]`, stores, compares, tests, atomics,
  indirect calls through GS) keep their existing instruction semantics; only
  the base changes from "Windows TLS block + fixed slot" to
  "guest base from `GuestThreadState`".
- `RDFSBASE`/`WRFSBASE`/`RDGSBASE`/`WRGSBASE` and `arch_prctl(ARCH_SET/GET_FS/GS)`
  operate on `GuestThreadState` fields and bump that segment's generation, so
  cached bases in translated traces can be invalidated at trace boundaries.

During the migration, hardware FS (when the CPU + Windows preserve it) remains
an opportunistic fast path for the Bionic fixed slots, guarded by the existing
VEH recovery. The end state removes the hardware dependency entirely: every
FS/GS access resolves through guest-owned bases.

## Syscalls: one native gateway

Every guest `SYSCALL` instruction in a prepared ELF image is replaced before
execution, either by `UD2` trapped to `winand_guest_raw_syscall`, or by a
direct call to a generated bridge that saves the full register frame and calls
the same dispatcher. A guest syscall therefore never reaches the Windows
kernel. The dispatcher implements the Linux x86-64 ABI (numbers, argument
registers RDI/RSI/RDX/R10/R8/R9, `-errno` returns, RCX/R11 clobber semantics)
using Windows facilities — including `WaitOnAddress`-based futexes, which are
process-local and noted as a limitation for cross-process futex semantics.

## Executable memory and translations

Guest executable pages have a lifecycle: writable while a JIT generates code,
then published executable. WinAnd tracks a mapping-level execution epoch and
separate published code-range generations keyed by backing identity (not just
virtual address, since JITs use writable/executable aliases of one section):

- `mmap` establishing an executable mapping assigns a mapping epoch but leaves
  the code unpublished. A successful translator callback through explicit
  publication or a registered `mprotect` transition makes only the translated
  backing range queryable. New aliases inherit the current mapping epoch, and
  their code queries are checked against the published backing ranges and
  return the matching range generation.
- `mprotect` gaining `PROT_EXEC`, `mremap`, and `munmap` advance the mapping
  epoch when the mapping topology changes. Published range generations remain
  stable for unaffected bytes; changed or withdrawn bytes require a new
  publication generation.
- `MAP_FIXED` materialization inside a guest reservation and same-file
  executable-tail replacement also invalidate the prior generation before
  exposing the remapped view. These mapping paths remain transitional: they
  are tracked, but they do not yet provide the unmodified ART dispatcher.
- A translated block is valid only while its recorded generation matches the
  current one; stale translations must not be entered.

The AOT-prepared images (framework ELF, app libraries, OAT) are translated
once at preparation time from the original bytes, which stay the integrity
baseline: the guest-visible mapping keeps the original bytes for self-checks,
while the CPU executes the translated shadow. Hashes of the original image and
of the translated pages are recorded in the WATLS plan manifest. A file hash
detects accidental changes and stale artifacts; it is not a signature.

## Universal dynamic-code execution

The long-term WUGE contract covers code generated or modified at runtime as
well as executable bytes loaded from ELF files. The source of a code stream
must not select a different instruction translator. A runtime may provide a
publication boundary and metadata adapter, while WUGE owns guest instruction
translation, code generations, dispatch, and invalidation.

This remains incomplete runtime behavior. `winand_guest_exec_generation`
tracks selected mapping and protection changes. WinAnd now assigns internal
identities to guest mappings, shares identities across shared file-backed
views, exposes explicit JIT publish/invalidate calls, and invalidates the
generation shared by executable mappings of a backing object. Publication
authorization is tracked by backing byte range, so translating one range does
not authorize other, untranslated offsets in the same object. The
published spans are sorted and adjacent spans in the same generation are
coalesced. Range queries and dynamic syscall trap validation use binary search
instead of scanning every published method.
publication call snapshots the code range, invokes the translator, and
restores the original bytes if translation, alias sealing, or instruction-cache
flush fails. It checks current executable page protection and flushes the
instruction cache. `winand_guest_jit_query` returns the WinAnd-owned backing
object ID, byte offset, and code-range generation only when the complete
requested range belongs to one translated and published span. Executable
aliases report the same range generation.
The explicit JIT publish and invalidate operations advance the mapping-level
execution epoch, withdraw only overlapping published bytes, and retain the
original range generations of unaffected spans. Newly published code receives
a new range generation. A query spanning multiple range generations fails.
Mapping-topology changes, such as partial unmap or remap growth/move, also
advance the mapping-level epoch while retaining unchanged published backing
bytes; shrinking a mapping preserves the epoch because its surviving bytes do
not change. Trap entries for removed guest addresses are retired, while traps
for unchanged published spans retain their range generation. Transitions that
can change bytes but lack an exact range still invalidate the whole object and
may cause extra recompilation; they also retire syscall trap registrations
for the object.
IDs are process-local and must not be persisted
across launches. Publishing seals writable-alias pages fully covered by the
published range; a partially covered boundary page remains writable because
unrelated allocator metadata can share it. New writable aliases of an already
published object are rejected. This page-granularity fallback does not prevent
writes to published bytes that share a writable boundary page, so it is not a
complete atomic publication barrier. Explicit range invalidation
withdraws that range, advances the mapping-level epoch, and then restores the
previous write permissions. Unchanged published ranges remain queryable at
their existing range generations. An `mprotect` transition on an actively
executable view that drops execute and grants write also withdraws the object
and restores its aliases before changing protections; a writable alias that
does not itself execute remains blocked while another view is published. The
transitional ART runtime patch calls
invalidation before reusing a code-cache range, then calls publication after
roots and stack maps are committed and before installing the method entrypoint.
`winand_guest_jit_publish` now requires a registered translator, locates a
tracked writable alias, and invokes the translator before sealing aliases and
publishing the generation. A missing translator or rejected code range fails
publication. The callback runs while the mapping registry is locked and must
not call back into its mapping APIs. The runtime producer must also prevent
concurrent writes while the callback validates and rewrites its snapshot.
When a translator is registered, `mprotect` gaining `PROT_EXEC` reuses bytes
when the requested backing range is fully covered by contiguous published
spans, including adjacent spans with different range generations, or routes
new bytes through the publication operation before applying executable page
protection. Reusing a published range also registers its syscall traps for the newly
executable alias or subrange. A rejected translation restores the original
bytes and leaves the mapping non-executable. Without a registered translator, the
transitional legacy `mprotect` path still exists and does not provide this
guarantee.

The `mprotect` boundary alone does not observe ART's production dual-mapped JIT
publication. In the pinned AOSP source, `JitMemoryRegion::CommitCode` copies
code through the writable alias and returns the executable alias;
`ScopedCodeCacheWrite` changes permissions only for debug builds or when dual
mapping is unavailable. The transitional ART runtime adapter therefore calls
WUGE from `JitCodeCache::Commit`, after code and metadata are committed but
before ART installs the method entrypoint. ART's x86-64 backend also reports
the instruction-only byte count before it aligns and appends literal/jump-table
data. WUGE uses that boundary to translate instructions without decoding the
trailing data as machine code. This is a compiler-specific portion of
`art-winand.patch`; `InstrumentationListener` is not a substitute because it
does not provide a compiled code range or a pre-entrypoint publication hook.

This adapter establishes a usable publication boundary for the pinned ART
build, but it does not gate every direct ART entrypoint through a WUGE
generation dispatcher. A thread that already holds a compiled-method pointer
can still enter code while its generation is withdrawn, and ordinary writes
through writable aliases are not comprehensively observed. Removing the
compiler-specific changes from `art-winand.patch` still requires a generic
publication boundary, instruction/data boundary metadata, execution leases,
and runtime metadata integration for GC, exceptions, stack walking, and
deoptimization.

The ART bridge registers a decoder-backed dynamic translator before loading
ART. It rewrites read-only FS memory operations whose absolute displacement
falls within one mirrored Bionic TLS pointer slot (offsets 0 through 88) to
the matching Windows TEB TLS slot. This includes the original 64-bit MOV loads
and other read-only operations, such as byte loads and compares. The slot at
Bionic offset 88 contains the current thread's ART `Thread*`; other slots
mirror their corresponding Bionic TLS values. Each inline TEB slot is probed
against `TlsGetValue`, and values are synchronized when a thread enters guest
FS and whenever the corresponding Bionic slot changes. Rewriting changes only
the FS prefix and fixed disp32, so instruction lengths, branch targets, and
ART native-PC offsets remain fixed. The translator decodes the complete
publication snapshot before copying any rewritten bytes. Guest `SYSCALL`
instructions become `UD2` traps registered to the same `winand_guest_raw_syscall`
gateway used by static ELF syscall sites; invalidation removes trap sites whose
two-byte instruction overlaps the invalidated backing range. Unchanged
published methods and their traps retain their range generations as the
mapping-level epoch advances. Executable aliases created after publication
receive trap registrations for existing translated syscall sites with the
source range generation. Before dispatch, the handler reads the trap
registration and validates its mapping and published-range generation under a
consistent registry lock snapshot. The current trap supports only the
unprefixed two-byte `SYSCALL` encoding; prefixed forms fail publication so the
resume PC cannot be miscomputed. Indexed or RIP-relative FS addresses,
accesses crossing a slot boundary, stores, GS operations, direct
`RDFSBASE`/`WRFSBASE`/`RDGSBASE`/
`WRGSBASE`/`SWAPGS` operations, invalid streams, and unavailable TEB slots
reject publication. Offline native preparation also rejects those direct
segment-base instructions. Windows integration tests exercise publication,
execution, syscall dispatch, alias coherence, and fail-closed behavior.

The dynamic translator linearly decodes its instruction range. The transitional
ART adapter now passes the x86-64 optimizing backend's instruction-only size
separately from `method_header->GetCodeSize()`, which includes the allocation's
constant/jump-table tail. The translator decodes only the instruction bytes;
publication still tracks the complete ART allocation. This resolves the
instruction/data boundary for that patched x86-64 backend, but it is not yet a
generic producer contract. Other producers must supply a validated instruction
range or equivalent reachability metadata. Do not skip undecodable instruction
bytes or call them padding: WUGE must know which offsets are instructions
before it can guarantee that FS/GS or syscall operations were not missed.

This is a first runtime translation path, not universal JIT support. It still
depends on patched ART output, does not translate unmodified ART's GS accesses,
and can reject methods containing unsupported operations. There is no
generation-aware execution dispatcher, general static/dynamic shared backend,
runtime metadata adapter, or translated-code reclamation protocol. Direct
segment-base operations are detected and rejected; their semantics are not
translated yet. ART JIT is
still opt-in and not declared safe. The pinned Zydis frontend reports
instruction boundaries, segment-memory operands, syscall instructions, and
direct branch targets, and rejects invalid or truncated streams. Do not
describe this subset as end-to-end or runtime-independent JIT support.

The implementation must preserve guest registers, flags, stack and ABI
behavior, memory ordering, and exception behavior. It must map translated PCs
back to guest PCs and preserve runtime metadata required for stack walking,
exceptions, garbage collection, and deoptimization. ART-specific metadata
belongs in an ART adapter. Publication and invalidation must prevent entry into
partially published or stale code, including through aliases and direct
branches. Old translated code can be reclaimed only after no thread can enter
it or return into it.

### `art-winand.patch` deprecation

`art-winand.patch` is deprecated as a transitional ART-specific execution
mechanism. It modifies ART's x86-64 compiler and runtime so portions of ART
can emit or use WinAnd-specific guest TLS access. It remains required by the
current pinned ART build and its provenance checks. Keep it available for
current builds and compatibility while WUGE's replacement is incomplete.
Do not add new architecture features to the patch when they belong in WUGE.

Deprecation does not change the independent source, checksum, architecture, or
compatibility validation for staged ART artifacts. Remove patch application,
patch-hash provenance, validation, and the patch itself only after unmodified
ART JIT code passes the dynamic-code correctness gates below.

### Dynamic-code implementation phases

| Phase | Capability | Status |
| --- | --- | --- |
| 1 | Guest thread anchor and FS/GS state | Implemented for documented current paths |
| 2 | Static ELF and prepared-code syscall/FS/GS translation | Implemented for supported instruction forms |
| 3 | Executable mapping generations | Partial. Selected mapping and protection changes are tracked; ordinary writes through writable aliases are not observed |
| 4 | Backing-object identity across mappings and aliases | Partial. WinAnd-owned IDs cover mappings and shared file-backed aliases; private mappings are distinct. The query API exposes object ID, offset, and code-range generation for one executable mapping range |
| 5 | Observable code publication and invalidation | Partial. Explicit JIT hooks advance the mapping-level epoch while preserving unchanged published range generations; `mprotect` translates new code or reuses an already published range for a late executable alias. Queries authorize only translated backing ranges. Mapping transitions without an exact code range can still invalidate the whole object, ordinary stores through aliases are not observed, and generic producer synchronization is not implemented |
| 6 | One translator and dispatcher for static and generated code | Partial. Static candidate validation and dynamic publication share the pinned decoder. Dynamic translation handles read-only absolute FS accesses contained within mirrored Bionic TLS slots 0 through 88 using same-length TEB TLS rewriting, and routes dynamic `SYSCALL` traps through the shared Linux syscall gateway. Indexed and RIP-relative accesses, stores, GS operations, and direct FS/GS-base operations are rejected; a generation-aware execution dispatcher and a common static/dynamic rewrite backend remain unsupported |
| 7 | Generation invalidation and safe translated-code reclamation | Partial. `winand_guest_jit_acquire`/`release` provide an opt-in per-object execution lease and require the identity/generation captured from a prior query, rejecting stale identity after address reuse. `InvokePublishedGuestCode` is a typed RAII call primitive that queries a published range, acquires its current identity, invokes the supplied function pointer, and releases on return or exception. It permits value and `void` returns, and rejects reference returns so the lease cannot end before the result is consumed. A Windows regression executes generated code through this primitive while invalidation waits for the call to finish, and checks stale identity rejection. ART and ELF entrypoints do not use the primitive yet, so direct entry remains unsafe and universal retirement is not implemented |
| 8 | Runtime metadata adapters, including ART GC and deoptimization | Planned |
| 9 | Remove the ART-specific patch after unmodified ART passes the gates | Planned |

### Dynamic-code correctness gates

Universal JIT support requires repeated Windows runs proving that static ELF
execution remains correct; ART-generated code is translated before
publication; writes through aliases invalidate all affected generations;
threads cannot enter stale code; translated register, flag, control-flow, and
memory behavior is correct; and ART stack maps, exceptions, GC safepoints, and
deoptimization remain valid. Run the JIT `sizing_flood.ps1` mode repeatedly,
exercise concurrent publication, modification, invalidation, and execution,
and observe compiled-method execution through DevTools. Passing static
translation tests or a JIT startup check alone does not satisfy these gates.

## Status

| Phase | Capability | Status |
| --- | --- | --- |
| 1 | TEB TLS anchor + `GuestThreadState` | Implemented (this change) |
| 2 | Guest FS/GS bases in `GuestThreadState` | Implemented (this change) |
| 3 | Thunks resolve via TEB anchor | Implemented: runtime FS thunks use the anchor when the probe-validated fast path is active (`BuildGuestFsAnchorPatch`, with the `fs:0` elision); AOT-prepared plans are now **WATLS003** (117-byte records, anchor fixup + flags; loader still accepts WATLS002 vector plans). Anchor plans fail loudly at load when the fast path is unavailable on the loading host |
| 4 | Unified syscall gateway | Implemented previously; audited in this change (see below) |
| 5 | Executable-memory registry and publication hooks | Partial: selected mmap generations, mprotect transitions, munmap, mremap, `MADV_DONTNEED`, and `msync(MS_INVALIDATE)` are tracked. When a translator is registered, gaining execute permission translates and publishes before making pages executable; explicit publication follows the same path. Queries authorize one translated backing span and return its code-range generation; invalidation withdraws overlapping bytes while unaffected spans retain their generations. Shared file-backed aliases receive WinAnd-managed identities, and publication flushes instructions and seals writable aliases. Writes through untracked stores and legacy transitions without a translator remain unsupported |
| 6 | Universal dynamic-code translator and execution dispatcher | Partial translator: Windows tests cover read-only absolute FS operations within mirrored Bionic TLS slots and dynamic syscalls through shared writable/executable aliases, including aliases made executable after publication. Indexed FS addresses, stores, GS semantics, unmodified ART output, and a dispatcher that routes all code entries through current generations remain unsupported |
| 7 | Execution leases and stale-code retirement | Partial primitive: acquisition checks the expected backing identity and range generation, then protects execution only when the caller holds the lease. ART's direct compiled-method entries do not acquire the lease, and no generic dispatcher exists |
| 8 | Integrity view / PC reconstruction | Implemented: original bytes remain the guest-visible baseline; every emitted thunk (prepared/runtime GS/FS, syscall stubs) registers a shadow-PC mapping (`winand_guest_pc_for_shadow`, `(thunk+0xN)` fault descriptions), persisted in framework bundles (format v3; v2 bundles read with an empty map) |
| 9 | Hot-trace optimization | Planned |
| 10 | Generic guest-PC translation map | Implemented as a tested value type for linear and expanded-instruction spans. It is not yet connected to dynamic JIT publication, ART `CodeInfo`, stack walking, GC, or deoptimization |

### Syscall gateway audit (phase 4)

Every guest `SYSCALL` in a loaded ELF image is neutralized before any guest
initializer runs, in `elf::Image` construction order:

- Inline sites are verified byte-for-byte, rewritten to `UD2`, and registered
  in the VEH trap set (`HandleGuestSyscall`); prepared images already carry
  `UD2` (`0f 0b`) from preparation and are trap-registered without rewriting.
- Fused `mov eax, nr; syscall` sequences become either a direct call to the
  generated register-saving bridge (`DispatchDirectGuestSyscall`) or `UD2` +
  trap, depending on policy.
- Snapshot restore re-registers trap sites from the capture before
  initializing.
- Guest `dlopen` delegates to the active guest linker, i.e. the same loader.

Both dispatch paths call `winand_guest_raw_syscall` (Linux ABI numbers,
arguments, `-errno` results, RCX/R11 clobber semantics) and then
`winand_reinstall_guest_fs`. Known limitation: ART JIT-compiled code that
issues raw syscalls other than through libc wrappers is not intercepted —
with JIT off (the shipped default) this does not arise; with JIT on, ART
reaches syscalls through libbionic-win PLT entries.

JIT remains **opt-in**: with JIT enabled, JIT-compiled code can still corrupt
values (object registers containing the ART `Thread*`, manifesting as
small-integer object pointers in Baker checks, failed string bounds in
`String.split` during class init, and wild card-mark stores). That defect is
tracked in [1-AOT-Translation.md](./1-AOT-Translation.md) and is not claimed
fixed by this architecture work; the storm repro
(`build/sizing_flood.ps1`, mode `vary`) must pass repeatedly with JIT on before
the default changes.

Root-cause status (this investigation): the corruption persists with
hardware-FS emulation only (`WINAND_FS_EMULATE_ONLY=1`), which exonerates
Windows FS-reset dynamics and the VEH recovery; it persists with either R11
or R10 as the FS ThreadAddress scratch (`WINAND_ART_FS_SCRATCH=r10`), which
exonerates the specific scratch register; fault captures show JIT methods
entered with the ART `Thread*` in an argument/object register (R12/R13),
with no direct `FS:[88]` load ever targeting those registers (traced via
`WINAND_FS_TRACE_CALLEE_SAVED=1`). Remaining suspects are stack-map/native-PC
metadata interactions in FS emission and entrypoint publication under
compilation churn. Diagnostic hooks retained: the two env vars above, the
JIT-cache window/backtrace dumps in the unrecovered-AV reporter, and the
shadow-PC thunk registry.
