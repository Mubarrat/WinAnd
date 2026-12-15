# 6. Unified Guest Execution (WUGE)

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
then published executable. WinAnd tracks each executable mapping with a
generation counter keyed by backing identity (not just virtual address, since
JITs use writable/executable aliases of one section):

- `mmap` establishing an executable mapping assigns a generation but leaves it
  unpublished. A successful translator callback through explicit publication
  or a registered `mprotect` transition makes only the translated backing range
  queryable. New aliases inherit the current object generation, and their
  queries are checked against the published backing ranges.
- `mprotect` gaining `PROT_EXEC`, `mremap`, and `munmap` bump or retire the
  generation.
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
publication call snapshots the code range, invokes the translator, and
restores the original bytes if translation, alias sealing, or instruction-cache
flush fails. It checks current executable page protection and flushes the
instruction cache. `winand_guest_jit_query` returns the WinAnd-owned backing
object ID and byte offset plus the current object generation only when the
complete requested range has been translated and published. Executable aliases
report the same generation for that range.
Invalidation currently advances the whole object's generation, including
disjoint offsets; this is conservative and can cause extra recompilation. IDs
are process-local and must not be persisted across launches. Publishing seals
registered writable aliases by removing write permission; new writable aliases
of an already published object are rejected. Explicit invalidation first
withdraws the object from identity queries, advances its generation, and then
restores the previous write permissions. Identity queries become valid again
only after a successful publish. An `mprotect` transition on an actively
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
When a translator is registered, `mprotect` gaining `PROT_EXEC` routes the
range through the same publication operation before applying executable page
protection. A rejected translation restores the original bytes and leaves the
mapping non-executable. Without a registered translator, the transitional
legacy `mprotect` path still exists and does not provide this guarantee.

The ART bridge registers a decoder-backed dynamic translator before loading
ART. It currently rewrites 9-byte 64-bit MOV loads from aligned Bionic FS slots
0 through 88 into same-length GS-relative reads from validated Windows TEB TLS
slots. The slot for Bionic offset 88 contains the current thread's ART
`Thread*`; other slots mirror their corresponding Bionic TLS values. Each
inline TEB slot is probed against `TlsGetValue`, and values are synchronized
when a thread enters guest FS and whenever the corresponding Bionic slot
changes. Since instruction lengths do not change, branch targets and ART
native-PC offsets remain fixed for these loads. The translator decodes the
complete publication snapshot before copying any rewritten bytes. Other FS/GS
forms, stores, syscall instructions, direct `RDFSBASE`/`WRFSBASE`/
`RDGSBASE`/`WRGSBASE`/`SWAPGS` operations, invalid streams, and unavailable
TEB slots reject publication. Offline native preparation also rejects those
direct segment-base instructions. Windows integration tests exercise
publication, execution, alias coherence, and fail-closed behavior.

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
| 4 | Backing-object identity across mappings and aliases | Partial. WinAnd-owned IDs cover mappings and shared file-backed aliases; private mappings are distinct. The query API exposes object ID, offset, and object generation for one executable mapping range |
| 5 | Observable code publication and invalidation | Partial. Explicit hooks and `mprotect` with a registered translator translate before publication and seal registered writable aliases; queries authorize only translated backing ranges. Generation invalidation remains object-wide, and ordinary stores through aliases are not observed. The ART producer lock supplies the current snapshot boundary; generic producer synchronization is not implemented |
| 6 | One translator and dispatcher for static and generated code | Partial. Static candidate validation and dynamic publication share the pinned decoder. Dynamic translation handles aligned Bionic FS-slot loads 0 through 88 with same-length TEB TLS rewriting. Other FS/GS operations, syscalls, and direct FS/GS-base operations are rejected; a generation-aware execution dispatcher and a common static/dynamic rewrite backend remain unsupported |
| 7 | Generation invalidation and safe translated-code reclamation | Partial invalidation: explicit publication, invalidation, executable-to-writable transitions, and alias sealing update mapping generations. Safe retirement while threads may still execute old code is planned |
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
| 5 | Executable-memory registry and publication hooks | Partial: selected mmap generations, mprotect transitions, munmap, mremap, `MADV_DONTNEED`, and `msync(MS_INVALIDATE)` are tracked. When a translator is registered, gaining execute permission translates and publishes before making pages executable; explicit publication follows the same path. Queries authorize only translated backing ranges, while invalidation advances the shared object generation conservatively. Shared file-backed aliases receive WinAnd-managed identities, and publication flushes instructions and seals writable aliases. Writes through untracked stores and legacy transitions without a translator remain unsupported |
| 6 | Universal dynamic-code translator and execution dispatcher | Partial translator: Windows tests cover aligned Bionic FS-slot loads through the publication callback and shared writable aliases. Other FS/GS forms, syscalls, unmodified ART output, generation-aware dispatch, and stale-code reclamation remain unsupported |
| 7 | Integrity view / PC reconstruction | Implemented: original bytes remain the guest-visible baseline; every emitted thunk (prepared/runtime GS/FS, syscall stubs) registers a shadow-PC mapping (`winand_guest_pc_for_shadow`, `(thunk+0xN)` fault descriptions), persisted in framework bundles (format v3; v2 bundles read with an empty map) |
| 8 | Hot-trace optimization | Planned |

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
