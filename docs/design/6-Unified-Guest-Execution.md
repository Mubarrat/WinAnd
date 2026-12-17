# 6. Unified Guest Execution (WUGE)

WUGE's external goal is coherent execution of all supported Android x86-64
code, including code generated or modified at runtime. The current implementation
is partial: selected static translations, mapping identities, dynamic code
publication, RX shadows, and explicit execution-lease APIs exist, but they do
not form one universal translation and dispatch path. The experimental ART
`JitMemoryRegion::CommitCode` detour was removed because its out-of-cache shadow
was not registered with ART and ART rejected its PCs during stack walking. ART
JIT requests now fail explicitly until WUGE's entry dispatch, metadata,
invalidation, and reclamation requirements are implemented. Compiled ART
execution is not supported or verified.

`docs/architectures/WUGE.md` is the normative architecture. This page records
implementation status against its WUGE-001 through WUGE-015 invariants and does
not redefine or relax them. WinAnd runs Android x86-64 code in a Windows
process, so guest Linux/Bionic thread state and syscall semantics must remain
separate from Windows-owned thread state, TLS, and host APIs. This page
supersedes the overlapping design notes in
[1-AOT-Translation.md](./1-AOT-Translation.md); that page remains a record of
the current FS/GS preparation formats until their migration completes.
## Normative target principles

The following statements describe the required end state from
`docs/architectures/WUGE.md`; they are not a claim that every path is already
implemented. The conformance table below records the current evidence.

1. **Windows owns host thread state.** Guest execution never changes the
   hardware FS or GS base, never treats Windows TEB state as guest state, and
   never executes a guest `SYSCALL` instruction on the host CPU.
2. **WinAnd owns guest thread state.** Android FS/GS bases, the Bionic TCB and
   DTV, and guest execution state live in a per-thread `GuestThreadState`
   allocated by WinAnd.
3. **One semantic translation backend handles all guest code**, regardless
   of origin (framework ELF, APK native libraries, AOT-prepared OAT, ART JIT
   output). Preparation and runtime adapters may use different orchestration,
   but they must share the same semantics and correctness contract. Current
   preparation and dynamic translation remain separate implementations; the
   shared segment-base thunk emitter alone does not satisfy this invariant.
4. **VEH handles only registered exceptional traps.** It dispatches registered
   syscall traps and reports faults; it does not translate guest instructions
   or repair host TLS.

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
  indirect calls through GS) must keep their existing instruction semantics;
  only the base may change to the corresponding guest base. Current support is
  limited to the forms explicitly listed in the implementation status below.
- `RDFSBASE`/`WRFSBASE`/`RDGSBASE`/`WRGSBASE` and `arch_prctl(ARCH_SET/GET_FS/GS)`
  operate on `GuestThreadState` fields and bump that segment's generation, so
  cached bases in translated traces can be invalidated at trace boundaries.

The runtime no longer probes or writes the hardware FS base, and no FS access
is recovered by a VEH handler. Prepared sites covered by existing templates
resolve through guest-owned state. The dynamic shadow translator now handles
the 32-bit and 64-bit `RDFSBASE`, `WRFSBASE`, `RDGSBASE`, and `WRGSBASE` forms
that fit its in-place branch patch, using `GuestThreadState` and advancing the
matching segment generation. It preserves guest flags, the target/source
register semantics, and the red zone. `SWAPGS`, RSP operands, and instruction
forms too short for the in-place branch are rejected. Static ELF/AOT planning
now emits the same segment-base thunk through the shared emitter, records the
operation in WATLS003, and validates it again before load-time anchor binding.
This covers only these four instructions in the selected preparation and
dynamic-publication paths. Dynamic guest GS supports selected absolute
operations and 32-bit/64-bit register `MOV` loads/stores with base, index,
scale, and displacement addressing. Non-absolute based/indexed FS register
`MOV` loads/stores use `guest_fs_base`; mirrored absolute Bionic TLS slots retain
their dedicated TEB-slot mapping. Other FS/GS operations and direct static ELF
entrypoints remain unsupported, so universal WUGE coverage is incomplete.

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

- `mmap` establishing a guest-executable mapping assigns a mapping epoch but
  leaves the host mapping non-executable. Explicit publication or a registered
  `mprotect` transition snapshots source bytes, copies them to private shadow
  memory, translates the shadow, changes it to RX, and only then makes the
  backing range queryable. New aliases inherit the current mapping epoch, and
  their code queries are checked against published backing ranges.
- `mprotect` gaining `PROT_EXEC`, `mremap`, and `munmap` advance the mapping
  epoch when the mapping topology changes. Published range generations remain
  stable for unaffected bytes; changed or withdrawn bytes require a new
  publication generation.
- Guest protections are stored per mapping range, including partial
  `mprotect` changes. Prefix/suffix unmaps, remap shrink/growth, moved remaps,
  fixed reservations, and same-file JIT tail splits retain those ranges. Source
  host pages remain non-executable; a moved mapping reapplies each range's
  readable/writable guest permissions while preserving the NX source boundary.
- A moved `mremap` currently requires every source range to be host-readable.
  It returns `ENOTSUP` for a range whose guest protection maps to `PAGE_NOACCESS`
  instead of temporarily widening access while guest threads may be running.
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
The code-producer API that kept writable aliases open has been removed because
it delegated later writes and invalidation to the producer without enforcing a
WUGE mutation barrier. The remaining publication paths seal every page touched
by the translated range. Stock ART has no active adapter that provides its
publication, dispatch, metadata, invalidation, and reclamation contracts.
The publication call seals writable aliases and removes host execute
permission from the source range before snapshotting. It creates a private
shadow copy and invokes the translator with read-only guest source and writable
shadow output. A failed translation discards the unpublished shadow and leaves
guest bytes unchanged; writable aliases are restored only for the unpublished
range. A successful shadow is changed to RX, instruction-cache flushed, and
stored with its source identity and generation. Invalidation never restores
host execute permission to the source. `winand_guest_jit_query` returns the WinAnd-owned backing
object ID, byte offset, and code-range generation only when the complete
requested range belongs to one translated and published span. Executable
aliases report the same range generation.
The explicit JIT publish and invalidate operations advance the mapping-level
execution epoch. Invalidation removes only overlapping published bytes and
preserves unaffected ranges and their immutable shadows. It waits for the
backing object's active leases before changing the registry. Writable-alias
protections are recorded per touched page; after invalidation, a page is made
writable only when no retained published byte in that backing object overlaps
the page. A partial invalidation that shares a page with retained code leaves
that page sealed while pages containing only retired code can be reopened.
Newly published code receives a new range generation. A query spanning a
retired hole or multiple range generations fails. The execution gate and
mapping-level epoch are still backing-object scoped, so invalidating one range
currently waits for leases anywhere in that object.
Mapping-topology changes, such as partial unmap or remap growth/move, also
advance the mapping-level epoch while retaining unchanged published backing
bytes; shrinking a mapping preserves the epoch because its surviving bytes do
not change. Trap entries for removed guest addresses are retired, while traps
for unchanged published spans retain their range generation. Transitions that
can change bytes but lack an exact range still invalidate the whole object and
may cause extra recompilation; they also retire syscall trap registrations
for the object.
IDs are process-local and must not be persisted
across launches. Publishing seals every writable-alias page touched by the
published range, including partial boundary pages that may also contain
unrelated guest data. A new writable alias is rejected when its mapped backing
range contains published bytes. Explicit invalidation withdraws only
overlapping spans; pages containing retained published bytes remain sealed.
An `mprotect` transition that drops execute or grants write invalidates the
affected backing range and is rejected if the requested writable pages still
overlap published code. Unrelated pages in the same backing object remain
available for writes. The
ART publication is not integrated. The previous detour returned a separately
allocated shadow entry without registering its PC range or metadata with ART;
stock `JitCodeCache` and stack walking rejected that entry. The detour and its
local-symbol lookup helper were removed. The generic publication API does not
replace ART entry dispatch, ART metadata mapping, alias invalidation, execution
leases, or safe reclamation.

Published Bionic JIT shadows now register a linear shadow-PC range with the
source guest address, backing object, backing offset, and code generation. The
mapping is removed when the owning immutable shadow is reclaimed, so a retired
shadow remains diagnosable while a lease still retains it. PC lookup during a
leased entry uses that lease's guest alias, which avoids reporting the alias
used at publication when execution entered through another shared mapping.
Leases that enter code are thread-affine and nested entries must unwind in
LIFO order. The SIGSEGV adapter exposes the reconstructed guest RIP to the
guest handler; if the handler leaves RIP unchanged, WinAnd resumes the exact
translated host instruction. Redirecting RIP to another guest address remains
unsupported without a generation-aware dispatcher. These mappings support
fault attribution for participating leased dynamic code; they do not create
ART CodeInfo, stack maps, GC safepoints, deoptimization, or cross-thread
unwind metadata.

Bionic VFS mutations of regular files participate in the same source-coherence
boundary. `write`, `pwrite`, `sendfile`, `ftruncate`, `fallocate`
that extends EOF, and `open(O_TRUNC)` identify mapped views by Windows volume
serial and file ID, withdraw every published range for each matching WinAnd
object, and restore writable aliases before the file mutation. The mapping
registry stays locked through the write so a new publication or lease cannot
race between invalidation and mutation. If an active execution lease exists,
the file mutation fails with `EBUSY` rather than blocking the guest thread that
may itself be performing the write. This covers mutations routed through the
Bionic VFS; writes performed by host APIs outside WinAnd remain unobservable.
WUGE-007 therefore remains partial. A Windows regression test checks rejection
during a lease and invalidation before a subsequent `pwrite`.
The ART bridge registers a decoder-backed dynamic translator before loading
ART. It rewrites supported read-only absolute FS accesses within mirrored
Bionic TLS slots 0 through 88 in the private shadow. Guest source bytes remain
unchanged. Guest `SYSCALL` instructions become `UD2` in the shadow; trap
registrations are keyed by shadow address and validated against source backing
identity, offset, and current code generation before dispatch to the common
Linux syscall gateway. The current dynamic translator rejects unsupported
segment forms and invalid instruction streams. It still linearly decodes the
producer-supplied instruction prefix; stock ART does not supply complete
reachability metadata, so embedded literal data inside that prefix can cause
publication rejection. Windows tests verify immutable source bytes, leased
shadow dispatch, dynamic syscall handling, aliases, and fail-closed behavior.

The shadow dispatcher currently serves callers using
`InvokePublishedGuestCode` or the C lease-entry API. It does not intercept
arbitrary function pointers, ART quick entrypoints, static ELF entrypoints, or
direct branches from code outside the leased generation. Guest mappings made
through the Bionic `mmap`/`mprotect` layer are host non-executable, including
before publication. The custom static ELF loader and other mappings outside
that layer are not yet routed through WUGE, so universal source non-execution
and entry dispatch remain outstanding requirements.

Pthread-key values retain callback lifetimes. `pthread_setspecific` acquires a
lease for a published Bionic JIT destructor; replacing the value, clearing the
key, deleting the key, or finishing thread cleanup releases that lease.
Invalidation therefore waits while the destructor remains reachable and while
it executes. Cleanup resolves the leased guest entry to its shadow. Static ELF
callbacks pin their owning image and use the same dynamic decoder and semantic
translator to build a temporary RX shadow for callback execution; the source
image is never invoked by this adapter. This callback adapter rejects syscall
sites and thunk-requiring operations because it does not yet carry the
universal dispatcher context. Unpublished or retired JIT callbacks are
skipped, and non-guest callbacks run only while `VirtualQuery` reports
committed executable memory. Static callbacks are dispatchable only when the
ELF loader has an exact function-symbol range for them. Hidden or otherwise
unregistered static callbacks fail closed because the loader does not yet
provide complete instruction-boundary metadata for them.

The dynamic translator linearly decodes its instruction range and now validates
every decoded direct control-flow target against that range's instruction
boundaries. A target outside the range is rejected until a generation-aware
cross-range link exists. Stock ART does not supply WUGE with a validated
instruction-only range. Other producers must supply a validated instruction
range or equivalent reachability metadata. Do not skip undecodable instruction
bytes or call them padding: WUGE must know which offsets are instructions
before it can guarantee that FS/GS or syscall operations were not missed.

This is a first runtime translation path, not universal JIT support. It does
not translate unmodified ART's GS accesses and can reject methods containing
unsupported operations. The dynamic publisher has a generation-aware lease
registry for explicit entries, but no universal dispatcher, general
static/dynamic shared backend, or ART runtime-metadata adapter. The shared
segment-base thunk handles the four supported base instructions in the
prepared and dynamic paths. Dynamic guest GS supports selected absolute
operations plus 32-bit and 64-bit MOV register loads/stores with base, index,
scale, and displacement addressing; other unsupported forms remain rejected.
ART JIT
is still blocked before VM creation and is not declared safe. The pinned Zydis frontend reports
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

### ART source patch removal

The former ART source patch files have been removed. New builds use the
unmodified ART runtime from the pinned Android system image; no ART source
patch is applied or required. Git history retains the old implementation.

ART source revision, artifact checksum, architecture, and compatibility
validation remain required for optional stock ART artifact overrides. The
legacy patched-artifact override is rejected. Removing source patches does not
mean stock ART JIT has passed the correctness gates below.

### Architecture conformance status

The following statuses describe current evidence, not a relaxed version of the
normative requirements in `docs/architectures/WUGE.md`.

| WUGE invariant | Current status | Evidence and remaining requirement |
| --- | --- | --- |
| WUGE-001 Host FS/GS state is never modified by guest execution | Partial / not conformant | Runtime TLS scopes no longer install guest FS, and prepared/dynamic translations rewrite the four supported segment-base instructions; static ELF entrypoints still bypass universal dispatch, so every guest instruction path has not been proven to preserve host bases. |
| WUGE-002 Guest FS/GS semantics use guest-owned state | Partial | `GuestThreadState`, TLS anchors, selected AOT translations, dynamic based/indexed FS/GS register `MOV` operations, and shared dynamic/AOT 32/64-bit segment-base thunks exist; broader memory forms and complete entry coverage remain. |
| WUGE-003 Guest Linux syscalls never execute directly on the host | Partial | Prepared ELF syscall sites use bridges or registered traps; arbitrary dynamically generated code and every entry path are not covered. |
| WUGE-004 All guest code sources use one translation architecture | Not implemented | Static ELF/AOT and dynamic-code processing still use distinct pipelines; no universal backend and dispatcher cover all sources. |
| WUGE-005 Original guest executable bytes remain authoritative | Partial | Dynamic publication snapshots immutable source bytes into RX shadows and Bionic guest mappings remain host non-executable; custom static loading and all runtime-generated code are not yet routed through this authority. |
| WUGE-006 Shared aliases resolve to consistent backing identities | Partial | WinAnd identities cover selected mappings and shared file-backed views; not every memory object and mapping operation is covered. |
| WUGE-007 Published code cannot be modified without invalidation | Partial | Known writable aliases are sealed by touched page, source mappings stay host non-executable after invalidation, and Bionic VFS writes/truncations invalidate mapped file-backed objects before mutation. Host writes outside WinAnd, other mapping producers, and every runtime mutation path are not observable yet. |
| WUGE-008 Publication is atomic and rejects incomplete translation | Partial | The generic publisher snapshots, validates decoded direct branch targets within its range, translates, seals, and records supported ranges; producer-proven instruction reachability, all runtime metadata, failure atomicity across every producer, and the complete registry transaction remain incomplete. |
| WUGE-009 All guest entrypoints use generation-aware dispatch | Not implemented | `InvokePublishedGuestCode`, lease APIs, published Bionic JIT pthread-key callbacks, and static ELF pthread-key callbacks with registered function-symbol ranges use shadows; ELF entrypoints, ART, hidden or unregistered callbacks, most other callbacks, indirect branches, and cross-generation paths bypass a universal dispatcher. |
| WUGE-010 Stale generations cannot receive new leases | Partial | Identity and generation are checked by the lease API and covered by Windows tests; not every entry uses that API. |
| WUGE-011 Shadow code is not reclaimed while reachable | Partial | Participating lease owners retain shadows, including published Bionic JIT pthread-key callbacks while stored and during invocation; a static ELF pthread-key callback pins its image while a temporary shadow executes. Untracked direct entries, returns, links, other callbacks, and exceptions remain uncovered. |
| WUGE-012 Guest instruction and ABI semantics are preserved | Partial | Tests exercise selected FS/GS, syscall, atomic, control-flow, and ABI cases; broad differential and adversarial coverage is missing. |
| WUGE-013 Runtime metadata remains correct | Partial for leased dynamic code; not implemented for ART | Published shadow ranges retain source identity, backing offset, generation, and PC mappings through shadow lifetime; lease-aware alias lookup and unchanged-RIP SIGSEGV resumption are tested. ART CodeInfo, stack maps, safepoints, root locations, deoptimization, stack walking, and redirected guest-PC dispatch are not integrated. |
| WUGE-014 Runtime adapters do not introduce independent translators | Partial | The removed ART detour no longer has an ART-specific translator; static preparation and dynamic translation are not yet one common backend. |
| WUGE-015 AOT and runtime translation obey the same semantics | Not implemented | The preparation and runtime paths have no comprehensive equivalence suite or shared complete translator implementation. |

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
arguments, `-errno` results, RCX/R11 clobber semantics). Dynamic ART-compiled code is not covered: ART JIT
requests fail before VM creation, so this syscall gate does not claim coverage
for generated ART methods.

The previous JIT execution path could corrupt
values (object registers containing the ART `Thread*`, manifesting as
small-integer object pointers in Baker checks, failed string bounds in
`String.split` during class init, and wild card-mark stores). That defect is
tracked in [1-AOT-Translation.md](./1-AOT-Translation.md) and is not claimed
fixed by this architecture work; the storm repro
(`build/sizing_flood.ps1`, mode `vary`) is a required verification gate after
the WUGE ART integrations are complete. ART JIT is rejected before VM creation
until then.

Root-cause status from the earlier JIT investigation is historical: its
hardware-FS switches and VEH recovery diagnostics have been removed. ART JIT
remains rejected pending the metadata, dispatch, invalidation, and reclamation
integration described above.
