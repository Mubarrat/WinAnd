# 6. Unified Guest Execution (WUGE)

WUGE's external goal is coherent execution of all supported Android x86-64
code, including code generated or modified at runtime. Current evidence
estimates implementation at 47.50% across WUGE-001 through WUGE-015. Selected
static translations, mapping identities, dynamic code publication, RX shadows,
and explicit execution-lease APIs exist, but they do not form one universal
translation and dispatch path. The experimental ART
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

## Implementation dependency order

WUGE invariant numbers identify required properties; they are not an
implementation sequence. Work is organized by dependency, with independent
tasks allowed to proceed in parallel after their prerequisites are established.

| Phase | Implementation focus | Primary invariants |
| --- | --- | --- |
| 0 | Establish the execution foundation: guest state, decoder and instruction boundaries, guest-memory access, source/backing identity, and validation results | Shared prerequisites |
| 1 | Establish guest instruction semantics | WUGE-004, WUGE-002, WUGE-003 |
| 2 | Close the host-state safety boundary, including mandatory preparation validation and snapshot provenance | WUGE-001 |
| 3 | Establish executable-code integrity: authoritative source bytes, shared backing identity, and mutation/invalidation coherence | WUGE-005, WUGE-006, WUGE-007 |
| 4 | Build the atomic publication transaction | WUGE-008 |
| 5 | Establish lifetime-safe execution: stale-generation admission followed by safe reclamation | WUGE-010, WUGE-011 |
| 6 | Route every guest entry through universal generation-aware dispatch | WUGE-009 |
| 7 | Complete execution semantics and runtime metadata | WUGE-012, WUGE-013 |
| 8 | Unify adapters and prove AOT/runtime equivalence | WUGE-014, WUGE-015 |
| 9 | Enable ART JIT after all required publication, dispatch, metadata, invalidation, and reclamation contracts are integrated | Integration target |

Implementation, integration, and conformance verification are tracked
separately. A mechanism existing in one adapter or a focused test passing does
not establish that every execution source satisfies the invariant. In
particular, Phase 3 establishes trustworthy source and mutation state; it does
not itself implement the Phase 4 publication transaction or Phase 6 universal
dispatch.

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
   but they must share the same semantics and correctness contract. The
   producer-independent classifier and instruction emitter are shared by the
   current preparation and dynamic-publication paths for admitted guest-sensitive
   instructions. Adapter-specific plan validation, trap registration, code
   publication, and incomplete source admission still prevent this from being
   a universal translation and dispatch path.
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

Machine-code thunks for prepared, static, and dynamic FS/GS instructions call
the documented `winand_guest_thread_state_current` helper. The helper uses the
Windows TLS API to resolve the current thread's guest state; generated code
saves guest-visible registers, flags, SIMD volatile state, and the red zone
around the Windows ABI call. Prepared WATLS007 records carry a zero helper
placeholder that the loader binds and validates. The inline TEB lookup remains
an optional optimization for C++ lookup paths only; generated guest code does
not depend on it.

The Bionic TLS layout itself is unchanged: slot 0 is the TLS self pointer,
slot 1 the thread ID, slot 5 the stack guard, slot 7 the ART thread pointer
slot, slot 8 the DTV, slot 9 Bionic TLS state, slot 10 the native-bridge
guest-state slot, slot 11 WinAnd's emulated ART GS base. Guest FS accesses
resolve against `GuestThreadState::guest_fs_base`; guest GS accesses against
`guest_gs_base`. Slot 11 remains a Bionic TLS compatibility mirror; WUGE's
exported guest-GS accessor reads the canonical `GuestThreadState` value.
`GuestThreadState` storage belongs to the host thread's C++ TLS lifetime, and
the Windows `TlsAlloc` anchor points to that storage for generated-code lookup.
Bionic-created pthreads invoke `winand_cleanup_guest_thread` after guest TLS
and pthread-key destructors, clearing the anchor; reattaching it on the same
host thread preserves guest bases and segment generations, as covered by
`winand_runtime.guest_thread_state`. Other host threads reclaim the state
object with their C++ TLS storage when they exit.

## FS/GS virtualization

Guest segment bases are ordinary values in guest-owned memory. Translation
turns a guest segment-relative operand into a host operand computed from the
guest base:

- Supported FS and GS operands are lowered through the corresponding
  `GuestThreadState` base obtained through the documented Windows TLS API. This includes
  dynamic 32-bit and 64-bit register `MOV` loads/stores with absolute or
  base/index/scale/displacement addressing.
- General forms (`fs:[rbx+rcx*4+disp]`, stores, compares, tests, atomics,
  indirect calls through GS) must keep their existing instruction semantics;
  only the base may change to the corresponding guest base. Current support is
  limited to the forms explicitly listed in the implementation status below.
- `RDFSBASE`/`WRFSBASE`/`RDGSBASE`/`WRGSBASE` and `arch_prctl(ARCH_SET/GET_FS/GS)`
  operate on `GuestThreadState` fields and bump that segment's generation, so
  cached bases in translated traces can be invalidated at trace boundaries.

The runtime no longer probes or writes the hardware FS base, and no FS access
is recovered by a VEH handler. The ELF loader API has no hardware-FS execution
mode: FIPS rebasing always includes declared FS patches, and ELF loading always
translates declared FS sites through the shared guest-state emitter. Prepared
sites covered by existing templates
resolve through guest-owned state. The dynamic shadow translator now handles
the 32-bit and 64-bit `RDFSBASE`, `WRFSBASE`, `RDGSBASE`, and `WRGSBASE` forms
that fit its in-place branch patch, using `GuestThreadState` and advancing the
matching segment generation. It preserves guest flags, the target/source
register semantics, and the red zone. `SWAPGS`, RSP operands, and instruction
forms too short for the in-place branch are rejected. Static ELF/AOT planning
now emits the same segment-base thunk through the shared emitter, records the
operation in WATLS007, and validates it again before binding the API helper.
WATLS005 and WATLS006 remain parseable for diagnostics and migration, but they
do not establish execution admission; prepared artifacts using older
Windows TLS-vector or inline-anchor encodings must be regenerated.
This covers only these four instructions in the selected preparation and
dynamic-publication paths. Dynamic guest FS/GS register `MOV` loads and stores
now include byte, word, dword, and qword operands with base, index, scale, and
displacement addressing. The shared emitter also supports `MOVZX` from byte or word memory,
`MOVSX` from byte or word memory, and `MOVSXD` from dword memory to a 64-bit
register. Dynamic FS/GS `TEST` immediate/register, `CMP` immediate/register,
and `MOV` immediate-to-memory forms now share the same 32-bit/64-bit effective-
address calculation, including SIB indexing, displacement, and address-size
override. The shared translator preserves operand order for register-first
and memory-first `CMP` forms, including the direction of subtraction for
condition flags. Register-source arithmetic restores the guest stack pointer
around operations that read RSP. `CMP` immediate supports sign-extended imm8 and imm32 forms. Dynamic
FS/GS memory `ADD`, `OR`, `AND`, `SUB`, and `XOR` now support register sources
and immediate group forms (sign-extended imm8 or imm32) at 32-bit and 64-bit
operand widths, now including byte and word operands. Byte/word `CMP` and
`TEST` immediate/register forms are translated with their width-specific opcode
and immediate encodings; byte/word `ADD`, `OR`, `AND`, `SUB`, and `XOR` register
and immediate forms use the same based/indexed address path. Legacy high-byte
register encodings remain rejected. Unary `INC`, `DEC`, `NOT`, and `NEG` now
support memory operands at byte/word/dword/qword widths. `ROL`, `ROR`, `RCL`, `RCR`, `SHL`/`SAL`,
`SHR`, and `SAR` support immediate, implicit-one, and guest-CL counts at those
same widths. Their arithmetic/logical flags are produced by the emitted native
operation, while address calculation and thunk cleanup preserve the guest
flags. LOCK-prefixed read-modify-write operations remain rejected until
an atomic publication-safe implementation exists. Legacy
high-byte register encodings are rejected rather than reinterpreted through a
REX-prefixed thunk; loads into RSP remain unsupported, while stores from the
guest RSP value preserve its original value. Other dynamic FS/GS operations
are rejected unless they have an explicit guest-base implementation; they are
not redirected to Windows TEB TLS slots.
FS/GS override prefixes on `LEA` are ignored and preserved because `LEA`
computes an effective offset without reading through the segment; regressions
cover both prefixes, but remain unbuilt and unrun.
`arch_prctl(ARCH_SET_FS/GS)` updates guest state and advances its segment
generation; `ARCH_GET_FS/GS` reads that state and reports invalid output
pointers. Prepared AOT translation still accepts only its explicitly listed
instruction forms, and direct static ELF entrypoints do not yet have universal
WUGE entry coverage.

## Syscalls: one native gateway

Every guest `SYSCALL` instruction in a prepared ELF image is replaced before
execution, either by `UD2` trapped to `winand_guest_raw_syscall`, or by a
direct call to a generated bridge that saves the full register frame and calls
the same dispatcher. At load time, every `0F 05` byte pair in executable
`PT_LOAD` file bytes must have a match in the validated plan; a missing,
incomplete, or extra plan rejects the image before entry. This check is
deliberately conservative while preparation lacks full instruction reachability
metadata. Published dynamic code rewrites
each decoded syscall to a registered `UD2` site before executable publication.
A guest syscall therefore never reaches the Windows kernel through these
admitted paths. The dispatcher implements the Linux x86-64 ABI (numbers, argument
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
not change. Syscall trap records are owned by their immutable shadow and remain
available only while an execution lease for that exact shadow generation is
active. This lets an already leased generation finish a syscall after source
invalidation while stale direct entries cannot use the trap. The records are
removed when the shadow is reclaimed. Transitions that can change bytes but
lack an exact range still invalidate the whole object and may cause extra
recompilation.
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

The write-fault path closes admission without waiting for leases already in
flight. Those executions retain their immutable shadows and finish; a release
decrements the still-preserved gate count after admission reopens. This avoids
waiting on a guest thread that itself faulted while executing a lease.

Published Bionic JIT shadows stage a linear shadow-PC range with the source
guest address, backing object, backing offset, and code generation. The runtime
activates that metadata only after the published-code registry accepts the
generation. The mapping is removed when the owning immutable shadow is reclaimed, so a retired
shadow remains diagnosable while a lease still retains it. PC lookup during a
leased entry uses that lease's guest alias, which avoids reporting the alias
used at publication when execution entered through another shared mapping.
Shadow relocation walks instruction locations in guest order and uses
binary search for local branch targets. Bionic uses the validated ordering
of guest and shadow offsets for binary search in both directions. At a
shared guest offset, lookup selects the instruction after any zero-length
continuations. Interior offsets in expanded instructions remain invalid
guest entry points.

The PC-map format also accepts explicit shadow-only continuation spans. They
map generated return/dispatch bytes to a guest PC boundary without claiming
source bytes, and source-entry lookup skips them. The dynamic translator emits
registered `UD2` gates for near guest CALL and RET instructions. Publication
records their source and shadow offsets transactionally; the VEH dispatches a
CALL through guest-state target resolution and a generation lease, then maps a
RET's guest-stack return PC back into the retained caller shadow before
releasing the callee. Windows regressions cover nested calls across code
objects, GS-based indirect CALL, return-PC validation, and an active nested call
completing while invalidation waits. An indirect JMP to a different published
code object enters the target lease before replacing the active frame, then
releases the previous lease while retaining the guest return PC. A Windows
execution regression verifies the target returns through the original root
frame. Direct JMP and Jcc instructions whose targets leave the current
translation range now use registered dispatch gates; internal direct branches
remain relocated native shadow instructions. Exception unwinding remains
incomplete.
Dynamic segment-base thunk mappings remain pending until their owning shadow
range is activated, and are removed with that shadow on rollback or reclaim.
Leases that enter code are thread-affine and nested entries must unwind in
LIFO order. The SIGSEGV adapter exposes the reconstructed guest RIP to the
guest handler; if the handler leaves RIP unchanged, WinAnd resumes the exact
translated host instruction. A changed guest RIP now resolves to a verified
shadow entry or performs a generation-aware tail transfer before resuming;
redirected-PC unwind metadata remains incomplete. These mappings support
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
Guest writes to sealed shared aliases now take a first-chance write-fault path:
WUGE closes new leases, invalidates every translated range on the backing page,
keeps already leased immutable shadows and their syscall trap records alive,
restores guest write permission, and resumes the faulting instruction. A new
Windows regression executes a guest store through that fault path and then
executes a rewritten `getpid` syscall from the same retired shadow before
returning; it also checks the source identity is no longer publishable and the
shadow metadata disappears after lease release. WUGE-007 remains at 55% because host writes outside WinAnd and mappings not created by Bionic are not
observable. This regression has not yet run on Windows.
The ART bridge registers a decoder-backed dynamic translator before loading
ART. It lowers supported dynamic FS/GS register `MOV` accesses through the
matching guest segment base in the private shadow. Unsupported FS/GS forms
fail closed instead of being redirected to a Windows TEB TLS slot. Guest
source bytes remain unchanged. Guest `SYSCALL` instructions become `UD2` in the shadow; trap
registrations are keyed by shadow address and validated against the active
lease's source object, backing offset, and generation before dispatch to the
common Linux syscall gateway. The trap record lives as long as its immutable
shadow, allowing a valid old lease to finish after source invalidation. The
current dynamic translator rejects unsupported
segment forms and invalid instruction streams. It still linearly decodes the
producer-supplied instruction prefix; stock ART does not supply complete
reachability metadata, so embedded literal data inside that prefix can cause
publication rejection. Windows tests verify immutable source bytes, leased
shadow dispatch, dynamic syscall handling, aliases, and fail-closed behavior.
The shared decoder identifies `INT`, `INT1`/`ICEBP`, `INT3`, and `INTO` as guest
software interrupts, and identifies `SYSENTER`, `SYSEXIT`, and `SYSRET` as
system transitions. Preparation and dynamic publication reject them until
WinAnd has guest interrupt and system-transition adapters; these instructions
are not allowed to reach Windows unchanged.

The shadow dispatcher currently serves callers using
`InvokePublishedGuestCode` or the C lease-entry API. It does not intercept
arbitrary function pointers, ART quick entrypoints, or direct branches from
code outside the leased generation. The current ELF process entry still goes
through `RunGuestElfProcess`: `winand_enter_guest_process` installs the guest
stack and directly jumps to `Image::EntryPoint()`. `Image::Initialize` also
calls initializer addresses directly. Static ELF callback symbols have a
temporary-shadow adapter, but it rejects syscall and thunk-requiring code and
does not acquire a generation lease. Guest mappings made through the Bionic
`mmap`/`mprotect` layer are host non-executable, including before publication;
the custom static ELF loader and other mappings outside that layer are not yet
routed through WUGE. These are concrete WUGE-009 bypasses, so universal source
non-execution and entry dispatch remain outstanding.

Pthread-key values retain callback lifetimes. `pthread_setspecific` acquires a
lease for a published Bionic JIT destructor; replacing the value, clearing the
key, deleting the key, or finishing thread cleanup releases that lease.
Invalidation therefore waits while the destructor remains reachable and while
it executes. Cleanup resolves the leased guest entry to its shadow. Static ELF
callbacks pin their owning image and use the same dynamic decoder and semantic
translator to publish an RX shadow for callback execution. Static shadows
bind the publisher's control-flow dispatcher at publication, so CALL, JMP
and RET gates can run independently of ART session registration. The source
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

The Windows preparation helper now combines unwind ranges with sized function
symbols and zero-sized local `STT_NOTYPE` labels from executable `.text`
sections. An uncovered local label is bounded by the next symbol in its
section; the regression fixture includes the `NterpNewInstance`/`NterpNewArray`
label pattern. These ranges are currently preparation-side analysis data only.
They are not serialized into the AOT plan, registered as runtime entrypoints,
or a substitute for validating every instruction boundary in the range.

This is a first runtime translation path, not universal JIT support. It does
not translate unmodified ART's GS accesses and can reject methods containing
unsupported operations. The dynamic publisher has a generation-aware lease
registry for explicit entries, but no universal dispatcher, general
static/dynamic shared backend, or ART runtime-metadata adapter. The shared
segment-base thunk handles the four supported base instructions in the
prepared and dynamic paths. Dynamic FS/GS supports byte/word/dword/qword MOV
loads and stores, MOVZX byte/word loads, MOVSX byte/word loads, and MOVSXD
dword loads to 64-bit registers with base, index, scale, and displacement
addressing. TEST immediate/register, CMP immediate/register, and MOV immediate
stores also use generalized based/indexed addressing. Based/indexed FS/GS
read-modify-write `ADD`, `OR`, `AND`, `SUB`, and `XOR` support register and
immediate forms at byte/word/dword/qword widths. `CMP` and `TEST` support
byte/word/dword/qword register and immediate forms with width-correct
encodings; LOCK-prefixed read-modify-write forms remain rejected.
Unsupported forms remain rejected.
ART JIT
is still blocked before VM creation and is not declared safe. The pinned Zydis frontend reports
instruction boundaries, segment-memory operands, syscall instructions, and
direct branch targets, and rejects invalid or truncated streams. Do not
describe this subset as end-to-end or runtime-independent JIT support.

The shared decoder records the target operand for indirect `CALL` and `JMP`
instructions, including register, base/index/scale, displacement, RIP-relative,
and FS/GS segment details. Near CALL and RET instructions in a published
dynamic range are replaced with registered `UD2` gates. The dispatcher resolves
direct or indirect CALL targets, including `call gs:[disp32]`, from the guest
register snapshot and guest FS/GS state; it leases the current target
generation, writes the guest return PC to the guest stack, and redirects to the
callee shadow. RET dispatch validates the guest stack return PC against the
retained caller generation, redirects to the caller shadow, and releases the
callee lease. A root guest return is handed back to the native adapter.

This execution path is narrower than universal control-flow support. Indirect
JMP, external direct JMP, and external Jcc use dispatch gates. Internal direct
JMP/Jcc remain relocated native shadow instructions; short local direct
branches are promoted to near forms before relocation so shadow expansion
cannot invalidate their rel8 targets. The Jcc dispatcher
evaluates all 16 condition codes from guest EFLAGS, selecting either the
direct target or the fallthrough instruction; cross-generation targets enter
the new lease before replacing the active frame. Unpublished or unregistered
targets fail closed. LOOP/LOOPE/LOOPNE and JCXZ/JECXZ/JRCXZ now use the same
generation-aware dispatch gate; the dispatcher applies the correct 32-bit or
64-bit count-register semantics without modifying EFLAGS. Guest exception
unwinding plus complete unwind metadata are not integrated. AOT preparation
emits WATLS007 for every prepared image. WATLS007 retains the TLS and packed
32-byte control-flow record layouts, including decoded CALL, RET,
indirect/direct JMP, Jcc, and LOOP-family sites such as GS-relative indirect
`CALL`/`JMP`
instructions like `libart.so:0x22c9e1`; those sites remain in the control-flow
table rather than the TLS candidate list. WATLS005 and WATLS006
remain parseable for diagnostics and migration, but are not accepted as
execution-admission evidence. `ParsePackedTlsPlan` validates the supported
formats using a compile-time NTTP/traits parser (`PlanMagic`,
`TlsPlanFormatTraits`, `TlsPlanParser`), checking header reservations,
SHA-256 digests, record bounds, mutually exclusive FS/GS flags, and non-overlap
with TLS patches. WATLS007 additionally binds the execution-admission policy
version and coverage attestation. Before admitting a WATLS007 image, the ART
bridge maps each prepared control-flow record through an executable ELF
`PT_LOAD` segment, checks its source bytes, re-decodes it with the shared
instruction decoder, and verifies the recorded kind and FS/GS override
metadata. Static ELF callback entrypoints then use the same
`PrepareStaticGuestFunction` translator, publication registry, registered
control-flow traps, and generation leases as dynamic guest code. This closes
the previous pre-VM rejection for the supported prepared control-flow kinds,
including external direct JMP/Jcc dispatch. It does not claim complete
whole-image prepared-plan execution, exception-unwind, or full ART JIT support.

The shared semantic library now has a pure operand resolver for register,
memory, RIP-relative, and FS/GS-based indirect targets. It consumes an explicit
guest register snapshot and a guest-memory reader. It re-decodes the original
instruction bytes and rejects stale or mismatched target metadata before using
them, then computes the effective address from guest state rather than host
FS/GS. A runtime adapter combines
that resolver with `winand_guest_jit_call_begin`, which resolves and leases the
current target generation. The lease uses a noncopyable, nonmovable, same-thread
RAII scope so normal C++ scope exit releases it in LIFO order. A guest-memory
reader is mandatory for memory-form operands; the resolver does not substitute
a host memory read for guest fault and ordering semantics. A regression invokes
a register target and a `call gs:[0x1d8]` operand through a guest-memory reader
fixture, then checks that invalidation prevents a later entry. A second test
holds the target lease across concurrent invalidation and verifies stale entry
rejection after return. Resolver and dispatch tests cover GS displacement, FS
with wrapping 32-bit indexed addressing, RIP-relative targets, register
targets, and read failure. A Bionic regression also verifies wrong-return
rejection, correct guest-PC resolution into a retained caller shadow, and
callee lease release across separate caller and callee code objects. A
concurrent image retirement also remains blocked while the callee lease is
active and completes after return. The focused Windows decoder, translator,
and Bionic tests pass. Dynamic CALL/RET, indirect JMP, external direct JMP, and external Jcc
dispatch are wired through the shared registry; local direct branches remain
relocated. New cross-generation Jcc/direct-JMP and signal-redirection tests
are added but not yet run. Exception unwinding, ART metadata adaptation, and
complete prepared-plan-driven whole-image dispatch remain open, so this does
not provide universal guest control-flow dispatch and the AOSP `libart.so`
gate remains blocked.

### WUGE-009 entry-path audit

Static ELF entry discovery no longer depends exclusively on `.symtab`. The
loader also reads supported `.eh_frame` CIE/FDE records and registers each FDE
range only when its complete extent is contained in an executable section or
an executable `PT_LOAD` segment. It locates `.eh_frame` through section names
when available and falls back to `PT_GNU_EH_FRAME` when section headers are
absent. This recovers local function extents from stripped and sectionless
production ELF files, while keeping unsupported FDE pointer encodings
fail-closed. When section headers are absent, the loader now also reconstructs
PLT entry extents from `PT_DYNAMIC`: it validates `DT_JMPREL`, `DT_PLTRELSZ`,
and `DT_PLTREL`, accepts only x86-64 RELA `JUMP_SLOT`/`IRELATIVE` records,
and also considers `GLOB_DAT`/`IRELATIVE` slots from validated `DT_RELA`
metadata for `.plt.got`-style entries. It matches those GOT slots against
executable RIP-relative indirect-jump stubs. It recognizes classic resolver
stubs and `ENDBR64`/BND-prefixed entries
without registering an entire executable load segment; sectionless fallback
scans at most 128 MiB of file-backed executable bytes and otherwise adds no PLT
ranges. Duplicate or malformed
dynamic tags, truncated relocation tables, non-executable resolver targets,
and unverified GOT references do not expand the entry set. The dedicated
stripped-fixture test removes `.symtab`, retains `.eh_frame`, and calls an
exported function that makes a direct call to an otherwise undiscoverable local
function. Portable synthetic tests now cover sectionless classic and CET/BND
PLT and `.plt.got` entries, mismatched GOT targets, and malformed relocation
lengths. The ELF
integration regression also removes the fixture's section table, verifies that
each recovered PLT range is retained in snapshot metadata, and requests its
immutable WUGE shadow; this Windows test has not yet run. FDE- and PLT-derived
ranges are entry-discovery metadata. A separate CFI reader now extracts
supported CIE/FDE instruction programs, validates their DW_CFA operands and
location advances, and rewrites each FDE location transition as
`DW_CFA_set_loc` against the translated shadow PC, including expanded
instructions and continuation
boundaries. The reader/rewriter is currently a tested metadata utility: it is
not yet attached to published shadow lifetimes, does not synthesize/register
complete shadow FDE records, and does not claim working exception unwinding.

| Entry path | Current behavior | WUGE-009 gap |
| --- | --- | --- |
| Android ELF process entry | [`RunGuestElfProcess`](../../winandsys/winand_runtime/src/guest_process_start.cpp) installs the guest stack, resolves `Image::EntryPoint()` through `winand_guest_jit_call_begin`, and jumps to the returned shadow while retaining the root generation lease for the child process lifetime. The Windows `winand_runtime.guest_process_start` gate passed (1/1) with the expected fixture status. | Process-entry admission still depends on the static ELF range being registered and publishable; guest termination and exceptional fiber teardown need dedicated lease-cleanup verification. |
| ELF CFI check | Bionic dispatches the registered ELF `__cfi_check` through a generation lease. The Windows regression keeps the source read-only and verifies call-depth cleanup. | Full exception propagation and other ART-managed entry paths remain open. |
| ELF initializers | [`Image::Initialize`](../../winandsys/winand_runtime/src/elf_image.cpp) resolves each `DT_INIT`/`DT_INIT_ARRAY` pointer through `winand_guest_jit_call_begin`, invokes the shadow entry, and releases the call lease on normal return. Its SEH boundary performs thread-affine guest-call cleanup on supported initializer faults. | The change has not yet been built or runtime-tested. Nested exception/unwind semantics and non-SEH failure paths still require verification. |
| ART VM startup and host-side JNI | [`art_vm_startup.cpp`](../../winandsys/winand_runtime/src/art_vm_startup.cpp) resolves `JNI_CreateJavaVM` and `registerFrameworkNatives` through `InvokeGuestCodeEntry`. The `JNIEnv` and `JavaVM` function-table calls used by VM startup, Activity/Looper integration, software rendering, and input dispatch now use `GuestJniFunction`, which routes guest entries through the shared callback adapter and keeps native callbacks on their direct host path. `DestroyJavaVM` uses the same callback adapter instead of calling an unclassified stored pointer directly. The Windows `winand_runtime.art_vm_session` gate passes (1/1) after a clang-cl rebuild. | This covers the audited host-side table callsites and VM lifecycle callback in `art_vm_startup.cpp`; it does not cover ART quick entrypoints, every ART-managed callback surface, ART metadata adaptation, or all AOSP `libart.so` entry paths. ART JIT remains rejected. |
| Published Bionic JIT callbacks | `pthread_setspecific` records a source identity and lease; cleanup resolves the leased shadow entry. | Covered only when the callback range has already been published by WUGE. |
| Static ELF pthread callbacks | The loader registers visible function-symbol ranges and a typed preparer; dispatch lazily publishes a shadow through the common translator and enters it through the generation lease API. Static publication now validates original `SYSCALL` bytes against shadow `UD2` bytes and atomically registers syscall trap records with source identity and generation. | Functions with unavailable instruction boundaries still fail closed; static syscall execution is covered by a new ELF getpid fixture, pending Windows build/runtime verification. |
| Dynamic control-flow | Published dynamic ranges emit generation-aware `UD2` gates for near CALL, indirect JMP, RET, external direct JMP/Jcc, and all LOOP/JRCXZ-family branches. Internal direct JMP/Jcc remain relocated direct code, with short local forms promoted to near encodings before relocation. CALL resolves and leases the target, applies guest stack semantics, maps RET through the retained caller generation, and releases the callee. Direct JMP/Jcc and LOOP-family dispatch resolve verified target entries and transfer the active lease across generations; Jcc evaluates all 16 EFLAGS conditions, while LOOP/LOOPE/LOOPNE/JCXZ apply guest RCX/ECX semantics without changing flags. | Complete exception unwinding, static entry coverage, and complete ART prepared-plan consumption remain incomplete. The new branch tests have not been run on Windows. |
| Bionic callback APIs | Property visitors/read callbacks, `malloc_iterate`, `ftw`/`nftw`, `android_dlwarning`, pthread/C11 starts, C++ and Bionic TLS destructors, and `dl_iterate_phdr` use the common typed callback adapter. Guest callbacks acquire a generation lease and fail closed; native callbacks retain their direct path. | ART quick entrypoints and remaining ART-managed callback surfaces are not yet covered. The newly added callback regressions have not been run on Windows. |
| Exception/signal redirection | The SIGSEGV/SIGTRAP path resumes the exact translated RIP when unchanged. A changed guest RIP resolves to an instruction entry in the current shadow or transfers the active lease to a separately published target generation before resuming. | Redirected-PC stack/unwind metadata and exception behavior across all guest callback and ART paths remain incomplete. The cross-generation regression has not been run. |

The host-side JNI audit now has one typed table-entry adapter. A table function
is never cached as a raw callable pointer by these adapters: `GuestJniFunction`
retains the typed ABI but enters the guest address through the common dispatcher
on every invocation. This includes JavaVM `GetEnv`, attach/detach, and
`DestroyJavaVM`; JNI reference management and exception handling; Activity,
Looper, renderer, and input dispatch operations. No JNI table call is treated
as a host-native callback. The native callback exception applies only to
callbacks supplied by the host to ART, not to ART-owned JNI table entries.

This audit records current bypasses; it is not a compatibility exception.
Direct paths must move under the WUGE dispatcher before WUGE-009 can be marked
implemented.

The implementation must preserve guest registers, flags, stack and ABI
behavior, memory ordering, and exception behavior. It must map translated PCs
back to guest PCs and preserve runtime metadata required for stack walking,
exceptions, garbage collection, and deoptimization. ART-specific metadata
belongs in an ART adapter. Publication and invalidation must prevent entry into
partially published or stale code, including through aliases and direct
branches. Old translated code can be reclaimed only after no thread can enter
it or return into it.

When a leased static ELF calls Bionic `dlsym`, executable native results
are registered as exact targets owned by that caller's ELF image, just
like its relocation-time imports. Non-executable results, guest code,
and lookups made without a static ELF lease do not add native targets.
Unregistering the ELF image drops its references. The dispatcher does
not admit arbitrary addresses from the same native DLL.

### ART source patch removal

The former ART source patch files have been removed. New builds use the
unmodified ART runtime from the pinned Android system image; no ART source
patch is applied or required. Git history retains the old implementation.

ART source revision, artifact checksum, architecture, and compatibility
validation remain required for optional stock ART artifact overrides. The
legacy patched-artifact override is rejected. Removing source patches does not
mean stock ART JIT has passed the correctness gates below.

### Phase 2 — source-bound executable admission

Phase 2 closes the WUGE-001 admission gap by making executable preparation
provenance explicit and mandatory. A prepared image is no longer considered
safe merely because its TLS or syscall preparation lists are empty: the
preparation pipeline emits WATLS007 for every image, including images with no
TLS patches or syscall sites. The format retains the existing TLS and packed
control-flow record layouts and adds an admission-policy version and an
explicit coverage attestation. WATLS005 and WATLS006 remain readable for
migration and diagnostics, but neither format is sufficient to admit an image
for execution.

`GuestExecutionAdmission` binds the original ELF source digest, final
executable digest, TLS payload digest, complete TLS-plan digest, syscall-plan
digest, policy version, and coverage flags. Its factory validates the WATLS007
plan and WASYSP03 syscall plan, requires both plans to refer to the same source,
and verifies the executable identity before issuing the admission capability.
The capability is invalid by default; callers cannot create a valid token by
supplying empty preparation lists. `elf::Image` requires the capability at
construction and checks it again before initialization and process entry.
Snapshot capture retains the same provenance. WFB1 v11 serializes the admission
fields and verifies them against the original ELF digest when writing and
restoring a framework snapshot; older WFB versions are not accepted by this
path.

This is an integrity and provenance boundary, not a cryptographic signature.
The coverage attestation is produced by the preparation pipeline and is not
independently re-disassembled at runtime. The existing FIPS preparation path
remains responsible for validating its translated image before admission.
The new Windows admission, snapshot, and end-to-end runtime tests were added,
but the Windows build and CTest suite were not run in the environment used to
prepare this status update. WUGE-009 remains separate: mandatory admission does
not itself route process entry, ELF initializers, or every callback through the
generation-aware dispatcher.

### Phase 3 — executable-code integrity

Phase 3 implements the source and mutation guarantees required before the
publication transaction can be treated as trustworthy. Its scope is limited to
WUGE-005, WUGE-006, and WUGE-007; publication atomicity (WUGE-008), generation
admission/reclamation (WUGE-010/011), and universal dispatch (WUGE-009) remain
later phases.

Dynamic publication retains an immutable copy of the original guest bytes in
the shadow owner and translates a separate shadow allocation. Guest-visible
source mappings remain the integrity baseline; translated bytes are never
written back into them. Shared disk/memfd mappings resolve through stable
volume/file identity and backing offsets, while ashmem and other special
section-backed descriptors use explicit WinAnd object identities. A shared
mapping that cannot establish a stable backing identity is rejected rather
than silently receiving an unrelated per-mapping identity. Private mappings
retain independent identities.

Writable aliases are sealed at host-page granularity. Each sealed page has its
own restoration record, so invalidating one page can reopen it while another
page of the same original publication remains published. Writes observed
through a sealed alias retire the affected backing page before the write is
allowed to proceed; a host-side writer encountering a concurrent retirement
waits for that transaction to finish and then revalidates the mapping. File
writes and truncation continue to invalidate mapped code before mutation.

Static image code-range registration now retains an immutable registration-time
byte snapshot. Static publication requires the submitted shadow source and the
current image bytes to match that snapshot; a source mutation between
registration and publication is rejected. This closes a gap in the static
publication admission check, but it does not undo preparation-time writes made
by the ELF loader before code-range registration.

The Phase 3 regressions cover a single publication spanning multiple pages,
partial invalidation, per-page alias protection restoration, a host-side write
fault that must wait for an overlapping retirement transaction, and static
source mutation after code-range registration. The Windows build and CTest
suite must still be run on the supported Windows toolchain before these
additions count as verified conformance.

### Phase 4 — atomic publication transaction

Phase 4 is limited to WUGE-008. The dynamic Bionic publisher already holds the
mapping registry lock while it snapshots the source, validates the translated
PC map and instruction entries, stages shadow and trap metadata, inserts the
published range, and activates the shadow mapping. Failure paths withdraw the
staged trap records, remove the code-range record, unregister shadow metadata,
and restore writable aliases. The static-image publication path now uses an
explicit rollback guard so allocation or registry failures after shadow-map
registration cannot leave a published-range record, shadow-PC mapping, or
control-flow trap behind. Adjacent source ranges are kept as separate registry
records unless they share the same shadow owner; merging distinct shadows under
one record would make later entry resolution use the wrong PC map and
executable allocation.

The static publication regression now publishes two adjacent source ranges
from one image and executes both independently, checking that each entry
resolves to its own shadow generation. Re-publication of an existing source
range is idempotent only when it names the exact already-published shadow and
generation; a different shadow for the same range is rejected. Every declared
instruction entry must map into the translated PC map. Direct branch targets
are validated against decoded instruction boundaries before translation.
Repeated static preparation reuses the admitted shadow when the source
extent, immutable bytes, dispatcher, and image generation still match.
Execution continues to acquire a generation lease.
Publication failures remain fail-closed, and a shadow is activated only after
its registry and control-flow metadata are staged.

These changes are not yet built or runtime-tested. The new static source-snapshot,
duplicate-publication, and instruction-entry checks therefore remain
unverified. They do not establish 100% WUGE-008 conformance. The producer-facing
instruction-reachability contract is not yet proven for every code producer;
ART JIT remains rejected; runtime-specific metadata is not attached by every
adapter; and deterministic failure injection at each transaction boundary is
still missing. The static ELF loader also still applies selected preparation
patches to its mapped executable image, which remains an outstanding WUGE-005
source-authority violation. No claim is made that Phase 3 or Phase 4 is
complete until those gaps are closed and the supported Windows build and test
suite pass.

### Phase 5 — lifetime-safe execution

Phase 5 establishes WUGE-010 and WUGE-011: stale generations must not admit
new execution, and a shadow allocation must remain alive while any admitted
guest frame can still reach it. The current lease implementation pins its
`ShadowCode` owner, uses a per-object `CodeExecutionGate` to linearize entry
against retirement, drains active leases before withdrawing affected published
ranges, and retains caller/callee generations across the supported translated
CALL/RET and cross-generation tail-transfer paths. Lease release is
thread-affine after entry and must follow the documented nesting order.

Mapping topology changes are part of the same lifetime boundary. Shrinking an
executable mapping with `mremap` now retires the removed backing tail before
its pages are decommitted. `munmap` retires the exact backing interval being
removed instead of advancing the object generation while leaving that interval
published. Retirement can release the mapping registry lock while waiting for
active guest frames, so these paths re-find and validate the mapping entry
before changing its extent. Writable aliases are restored only after the
removed interval no longer has published code; pages still containing
published code remain sealed.

Regressions were added for shrinking and regrowing a published anonymous
mapping, unmapping shared executable aliases, and prefix/suffix unmapping while
checking the surviving published ranges. These tests have not been run on the
supported Windows toolchain in this environment.

This does not complete Phase 5. Not every guest entrypoint, callback, process
entry, or initializer is routed through a lease. Exception-unwind cleanup,
Android exception delivery, stack-walk recovery, and all runtime-specific
reachability paths are not proven. In particular, a lease API cannot protect
an entry path that bypasses it. WUGE-010/011 remain partial until universal
entry routing and all reachable shadow owners have conformance tests and pass
the supported Windows build and runtime suite.

### Architecture conformance estimates

**Static source range validation (2027-01-02):** The Windows clang-cl build
and focused CTest gates passed for ELF execution, stripped ELF code ranges,
and the guest translator (3/3). Static cache hits validate the registered
source extent; misses use the common decoder without trimming undecodable
trailing bytes. The new fixture rejects a valid RET followed by a truncated
instruction. Making the existing callback fixture's source non-executable
caused a Windows access violation in CTest and remains unresolved. This
does not close WUGE-005 or change the conformance estimates.


**WUGE syscall gateway (2027-01-02):** The Windows clang-cl build and
the full Bionic CTest gate passed (1/1). The libc wrapper and raw x86-64
syscall now share process-private expedited `membarrier` support. Query
reports only supported commands; an unregistered call, invalid flags,
and the unsupported sync-core variant fail with guest errno. This
does not establish ART startup or change the WUGE conformance estimates.


**WUGE Windows regression run (2027-01-02):** The Windows clang-cl build
and eight focused CTest gates passed: ELF execution, stripped code ranges,
process entry, guest translator, native import dispatch, native preparation,
framework bundle round-trip, and Bionic JIT identity. These results do not
verify packaged ART execution or change the WUGE conformance estimates.

**Windows verification (2026-12-31 to 2027-01-01):** Focused Windows
clang-cl/Ninja gates passed for ELF image lifetime and framework bundle
round-trip (2/2), corrected WUGE lease fixtures (3/3), ELF execution and
image lifetime (2/2), native preparation (1/1), and Binder services (1/1).
Native preparation uses the production WATLS007 parser for Nterp GS
load/push, a tagged FS segment-base operation, and a segmented indirect CALL.

The full Windows CTest run on 2026-12-31 passed 83/92. CW32 private objects,
full Bionic, and all seven packaged ART gates failed or timed out. DevTools
located the Bionic timeout in a reusable pthread barrier. The new 2,048-round
test timed out before the fix (0/1); the futex now compares the generation
instead of an arrival count that can recur in the next round. The Windows
clang-cl/Ninja build with AOSP staging passed, followed by barrier, full
Bionic, and WUGE JIT identity passing 3/3 on 2027-01-01.

Separate AOT and JIT-at-first-use gates built with clang-cl and passed 0/2.
The AOT gate disables JIT and requires compiled app OAT execution and a
visible window. The launch reached the VM startup diagnostic, did not render
a frame, and reported no staged app OAT in its isolated cache. WUGE rejected
the JIT launch. A separate profiled launch still logged ELF symbol indexing
and range registration (for example, libcodec2_vndk.so: symbols=36978us,
register=52041us). These results do not establish map-only startup or
packaged first-frame visibility. All 15 WUGE conformance estimates remain
unchanged (mean 47.50%).

**Private ELF callback lifetime (2026-12-31):** Private ELF unload
now leaves teardown to the Bionic program-header owner. Pending TLS and
pthread destructors can still dispatch against the pinned image; its
allocation, TLS module and code registration retire with the final owner.
The Windows clang-cl/Ninja build staged a fresh framework bundle.
Focused CTest passed 2/2: ELF image lifetime and framework bundle
round-trip. This does not prove mapped-view callback lifetime or universal
reclamation. The 15 conformance estimates are unchanged (mean 47.50%).

**Pre-boot launcher reuse (2026-12-31):** With a staged Windows
clang-cl/Ninja build, the packaged Breezy Weather relaunch reused the
existing broker task and exited with code 0 in about 0.30 seconds. The
second process did not open the guest bundles or create a window. The
existing window was visible under the earlier reveal policy (1008 x 729 client area); foreground activation
was attempted but did not change the foreground window in this run.
Focused CTest: 4 passed, 0 failed. This path does not deliver a Binder
Intent and did not add WUGE invariant coverage. All 15 conformance
estimates are unchanged; their arithmetic mean is **47.50%**.

**First-frame window reveal (2026-12-31):** The Win32 host stays hidden
during startup and is shown only after successful frame presentation and
DirectComposition commit. It then requests foreground activation. The
Windows clang-cl/Ninja build with AOSP staging passed. Focused CTest:
6 passed, 0 failed, including software and DirectComposition regressions
that check the first committed frame reveals the host with non-zero
client bounds. No WUGE estimate changed.

**First-frame-only reveal verification (2026-12-31):** The complete
Windows CTest run passed 78/91. The new software and DirectComposition
visibility gates passed; they assert the host HWND is hidden before frame
presentation, then visible with non-zero client bounds after the first
committed frame. The packaged Breezy Weather first-frame test still timed
out at 180 seconds, and all seven configured ART DevTools gates failed or
timed out. No claim is made that a packaged Android frame was rendered.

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

Each percentage estimates source-level implementation progress for its
invariant, with small fractional increments for narrowly completed mechanisms.
The 15 estimates have equal weight in the 47.22% aggregate. They are not test
pass rates or claims of conformance: unbuilt or unverified changes are marked
explicitly and do not count as verified evidence. 100% requires the
architecture's complete implementation and verification evidence. The
normative requirements in
`docs/architectures/WUGE.md` are unchanged.

| WUGE invariant | Completion estimate | Evidence and remaining requirement |
| --- | --- | --- |
| WUGE-001 Host FS/GS state is never modified by guest execution | 85% | Every prepared ELF/OAT image now requires a source-bound WATLS007 plan before execution. The plan carries an explicit admission-policy version and coverage attestation; WATLS005/006 remain parseable for diagnostics but cannot authorize execution. `GuestExecutionAdmission` is created only after the TLS and syscall plans are parsed, their source digests agree, required coverage is present, and the final executable digest is bound. `elf::Image` construction and initialization reject a missing or mismatched admission token, including an omitted plan that would otherwise look like an empty preparation list. Snapshot capture retains the admission provenance, and WFB1 v11 serializes and validates the source, executable, TLS payload, TLS-plan, and syscall-plan digests before restore. The preparation plan validates supported `RDFSBASE`/`WRFSBASE`/`RDGSBASE`/`WRGSBASE` operations; runtime leaves the mapped ELF bytes unchanged and emits their GuestThreadState thunks into immutable WUGE shadows. `SWAPGS` and unsupported segment operations remain rejected. Dynamic Bionic code uses the shared translator, and ART JIT requests fail before VM creation. `GuestFsScope` only synchronizes Bionic slots through Windows TLS APIs, while `GuestGsTranslationScope` only tracks translation depth. Source inspection found no host-runtime FS/GS base write instructions. Existing Windows tests cover translated guest writes, plan parsing, and prepared process entry; the new admission and WFB1 v11 regressions were added but the Windows build/runtime suite was not run in this environment. The admission record is a source-bound integrity attestation, not a cryptographic signature, and its coverage claim is not independently re-disassembled at runtime. ELF initializers and process entry now resolve through the common generation-aware dispatcher (WUGE-009). |
| WUGE-002 Guest FS/GS semantics use guest-owned state | 47.2% | `GuestThreadState` owns both bases; prepared and static thunks bind the documented TLS API helper, and the dynamic translator sends supported absolute and based/indexed FS/GS `MOV`, `MOVZX` word loads, word stores, and 32-bit `LOCK CMPXCHG` (including RSP-based addresses and supported RSP stores), plus based/indexed `TEST` immediate/register, `CMP` immediate/register, `ADD`/`OR`/`AND`/`SUB`/`XOR` read-modify-write operations (register and immediate forms at dword/qword widths), and immediate `MOV` stores, qword push, and the specific Nterp address-size load through guest state. LOCK-prefixed arithmetic remains rejected rather than weakening atomicity; these new arithmetic regressions are added but not yet built or run. Selected memory forms preserve 32-bit address-size semantics by wrapping the effective offset modulo 2^32 before adding the guest base; the new regression checks high register bits and wraparound, but remains unbuilt and unrun. Loads into RSP fail closed because the current thunk must retain its host stack. FS/GS override prefixes with no consuming memory operand are now decoded as ignored prefixes and preserved byte-for-byte; the regression has not been built or run. `arch_prctl` GET/SET advances generations. `GuestFsScope` treats `GuestThreadState` as authoritative for FS/GS bases across host callback boundaries while keeping the Bionic TCB/DTV slots separate; the passing Windows `guest_code_translator` regression writes guest bases through translated instructions, enters and leaves the callback scope, and verifies both values and generations persist. Unsupported decoded forms fail closed before publication/preparation. The dynamic callback supports capacity-bounded variable-size output and validates complete guest-to-shadow PC maps. Short forms such as `mov fs:[rcx], sp` expand to a five-byte shadow branch, with following entries and PC-relative references relocated through that map. Broader opcode support and universal entry coverage remain compatibility limits tracked under WUGE-004/009. Windows regressions also cover segment-base operations, FS/GS register MOV, dynamic FS TEST and qword push, indexed MOVZX and word stores, an RSP-based FS load, storing RSP through FS, and indexed locked CMPXCHG. Static ELF callback preparation now emits and registers owner-bound RDFSBASE/WRFSBASE/RDGSBASE/WRGSBASE thunks using the same guest-state helper; a focused RDFSBASE callback regression is added but not yet run. Static ELF segment thunks now occupy the unused tail of their owning shadow allocation, avoiding a second section mapping that cannot be placed inside the reserved bundle arena; the helper resolves GuestThreadState on the executing thread rather than requiring it on the preparation thread. A reserved-arena RDFSBASE regression verifies that the thunk and shadow share the owner allocation, but it has not yet run on Windows. Static function translation also dispatches external direct JMP/Jcc transfers and keeps internal branches as relocated direct code. |
| WUGE-003 Guest Linux syscalls never execute directly on the host | 65% | WASYSP03 binds the preparation-time executable-code disassembly scan and decoded syscall records to the source ELF hash and system-instruction policy. Runtime validates each declared syscall site against the admitted original executable bytes. Dynamic publication and static ELF entry translation rewrite decoded syscalls only in shadow-owned code, verify the source opcode and emitted `UD2` gateway, and register each trap with the owning shadow generation; the VEH dispatches only for the matching shadow and source-generation lease, including while a retired shadow finishes after invalidation. Static ELF loading no longer rewrites source syscall bytes or installs per-image trap addresses. The Windows `winand_runtime.guest_code_translator` test passes for a syscall reached from a secondary function entry in the same shadow allocation. Linux `INT 0x80`, `INT1`/`ICEBP`, `INTO`, `SYSENTER`, `SYSEXIT`, and `SYSRET` remain rejected. A one-byte `INT3` remains preserved and does not by itself require ELF function-range metadata; its registered shadow exception is delivered as guest `SIGTRAP`. Stock ART JIT and unadapted code sources are rejected before execution; universal source admission remains part of WUGE-004/009. |
| WUGE-004 All guest code sources use one translation architecture | 45.2% | A producer-independent instruction classifier/emitter represents ordinary instructions, exact Linux `SYSCALL` sites, the byte-identical x86 `INT3` breakpoint instruction, rejected guest software interrupts and privileged system transitions, and supported FS/GS operations. Runtime decoding, APK preparation, and AOT preparation use shared classification rules. The shared emitter reclassifies each decoded instruction before emission and rejects stale or mismatched semantic records; malformed decoded lengths fail closed. Dynamic publication and static ELF entry preparation route syscall replacements through the common emitter; APK/AOT syscall sidecars remain validated admission artifacts, while the mapped ELF retains its original syscall instructions. Prepared, legacy ELF, and fixed-slot ELF TLS paths use the shared FS/GS classifier/emitter. Static ELF segment-thunk placement now uses the same emitted operation while storing its immutable thunk in the owner shadow allocation; Windows integration remains unverified. ELF plan validation and trap registration remain adapter-specific, full-code admission and ART code production are incomplete, and no universal dispatcher covers every source. ELF import resolution now records exact executable native-function targets against the importing image, and snapshot restore reconstructs the same registry; direct guest CALL and PLT indirect-JMP paths route those imports through the native SysV ABI while preserving the caller shadow continuation. The new regression covers both paths but has not been run on Windows. An effective ART JIT request now fails before ART is mapped; the dynamic translator is registered only after that admission check and is removed when the ART session tears down. |
| WUGE-005 Original guest executable bytes remain authoritative | 30% | Windows bundle round-trip passes with the source-text fixup rejection regression; the 30% estimate remains unchanged because static source mappings can still carry host execute permission. Dynamic publication snapshots source bytes into an RX shadow, leaves the guest mapping non-executable on the host, and now limits execution leases to the translated instruction prefix so literal tails cannot be entered. The generic `Image::CodePatch` mutation API and its loader-side in-place replacement loop have been removed; a regression loads the same ELF twice and checks that both copies retain their original function behavior. ELF loading now validates standalone and fused syscall records against the admitted original bytes without rewriting either site or installing a per-image direct-call bridge. The verified syscall-translated sidecar is retained for plan and FIPS-integrity validation but is no longer mapped as guest source. Static entry translation emits UD2 gateways into generation-owned shadows and registers them with the shadow generation. Windows execution regressions now exercise standalone and fused syscalls through `InvokeGuestCodeEntry` and assert the mapped source bytes remain unchanged; they have not yet been built or run. Other runtime-generated code sources and some loader/runtime adapters are still not universally routed through publication, so this invariant is not yet satisfied. |
| WUGE-006 Shared aliases resolve to consistent backing identities | 55% | Shared disk/memfd views use volume/file identity and backing offsets; ashmem and binder section-backed aliases carry explicit WinAnd object identities. Shared mappings without a stable identity are rejected rather than assigned unrelated mapping-local IDs. Windows regressions cover duplicated ashmem aliases, equal object identity/offset/generation, invalidation propagation, and private memfd views with independent identities and generation survival. A new regression maps the same memfd through a duplicated descriptor and requires its published identity and backing offset to match the original view; it has not been built or run. Cross-process identity/coherence is not covered; `fork()` remains unsupported. |
| WUGE-007 Published code cannot be modified without invalidation | 55% | Known writable aliases, including ashmem aliases, are sealed by touched page, with one restoration record per page even when one publication spans multiple pages. A guest write fault withdraws the full backing page from publication, blocks new leases, preserves active immutable shadows and their shadow-owned syscall traps, restores guest write permission, and retries the original instruction. Windows regressions execute a store and rewritten syscall through a sealed alias, verify publication withdrawal and shadow retention, and verify a leased writer can progress while external invalidation waits without taking the mapping lock in the VEH. `libbionic-win.all` passed with those earlier tests. New regressions cover partial invalidation of a multi-page publication and a host-side write fault concurrent with retirement; they have not been built or run. Bionic VFS `write`, `pwrite`, `sendfile`, and `ftruncate` invalidate mapped file-backed objects before mutation; a dormant lease is barred from entering after retirement, while already admitted immutable-shadow execution may finish. The updated VFS regression passed through all four mutation cases. Host writes outside WinAnd and mappings not created by Bionic remain unobservable. |
| WUGE-008 Publication is atomic and rejects incomplete translation | 45% | The dynamic publisher snapshots source bytes, validates decoded direct branch targets and instruction entries, translates, stages the source-to-shadow and trap records under the mapping lock, then activates shadow metadata. Static-image publication now has rollback coverage for failures after shadow registration, and adjacent source ranges with distinct shadow owners cannot be coalesced into one record. Failures remove staged metadata and restore alias write permissions. Producer-proven instruction reachability for every producer, deterministic failure injection at every transaction boundary, ART/runtime metadata integration, and one shared transaction contract across every producer remain incomplete. |
| WUGE-009 All guest entrypoints use generation-aware dispatch | 26.4% | The Windows read-only source regression verifies leased ELF CFI dispatch; the estimate remains unchanged while universal entry coverage is still unverified. `InvokePublishedGuestCode`, `InvokeGuestCodeEntry`, lease APIs, and published Bionic JIT pthread-key callbacks use shadows. Verified Windows evidence: `winand_runtime.art_vm_session` passed 1/1 after clang-cl rebuild, covering native host callback fallback and `DestroyJavaVM` callback dispatch. The 90-test baseline remains 76/90 passing (14 failed/timed out) until rerun. ART startup invokes registered exports through the typed dispatcher, but large ART symbols remain subject to unsupported-instruction rejection. Static ELF exports, private local-symbol ranges, and validated `.eh_frame` FDE ranges are registered for lazy preparation through the shared translator and generation-aware callback dispatcher; WFB1 v11 preserves captured local ranges and their admission provenance across framework snapshot restore. FDE discovery covers stripped `.symtab` and sectionless images when their CIE/FDE pointer encodings are supported and their ranges are contained in executable sections or executable load segments. Registration does not route all entrypoints: functions without symbols or supported FDEs and other dynamic transfer sources remain gaps. ELF initializers and ELF process entry now resolve through `winand_guest_jit_call_begin` and execute the returned immutable shadow under a generation lease. Process entry retains its root lease until Bionic terminates the child process; dispatcher admission failure is fail-closed. Static segment helper transfers now remain inside the owning shadow allocation and carry owner-bound thunk metadata, but this does not close entry paths that lack a registered function extent. This process-entry change has not yet been built or runtime-tested. Bionic guest-call leases retain and resolve the caller generation on return. Dynamic CALL/RET dispatch covers guest stack behavior, caller-PC mapping, nested generations, and invalidation. Dynamic indirect JMP transfers the active lease to verified published target generations, with a Windows execution regression across separate code objects. AOT preparation emits WATLS007 for every prepared image and retains decoded CALL/RET, indirect/direct JMP, Jcc, and LOOP-family sites in its packed control-flow table. The ART bridge now validates those records against executable ELF bytes and the shared decoder; static ELF callback preparation publishes the same control-flow traps and generation-aware dispatcher used by dynamic code. Static callback preparation also publishes owner-bound guest FS/GS thunks through the shared translator. Direct control-flow transfers may enter a helper thunk only when its published owner matches the currently active shadow generation; an unrelated or retired thunk is rejected rather than treated as an independent guest entry. This owner-checked transfer path has a registry regression but has not yet been built or runtime-tested. This batch also registers exact executable native import targets against their importing ELF image, including after snapshot restore. Direct guest CALLs enter those native SysV functions with a shadow return continuation; PLT indirect JMPs either retain an already-shadow return address or replace a guest return PC and retire the PLT lease before entering the host target. Unregistered and guest ELF/JIT addresses are not classified as host imports. Direct-import and PLT regressions are added but have not been run on Windows. Static ELF syscall sites now use a dedicated publication API that validates source `0F 05` and shadow `0F 0B`, registers generation-bound syscall traps in the same rollback-protected publication transaction, and retires those traps with the shadow lifetime; a lazy static-ELF getpid regression was added but has not yet been built or run. Guest exception unwinding through translated shadow PCs, ART quick entrypoints, hidden callback surfaces, complete prepared-plan-driven whole-image control-flow dispatch, and full AOSP `libart.so` staging remain incomplete. JNI/JavaVM function-table calls are now dispatched, but their ART-managed callback counterparts remain outside this host-call adapter. External direct JMP/Jcc transfers use the generation-aware dispatcher. LOOP/LOOPE/LOOPNE/JCXZ-family branches now always dispatch through it, preserving RCX/ECX decrement, ZF conditions, address-size semantics, and guest fallthrough across generations. Guest signal-action callbacks now resolve guest addresses through the generation-aware call dispatcher, retain the lease through callback completion, fail closed when no published generation exists, and release nested leases if a guest callback raises SEH; native host callbacks remain on the host path. A regression exercises a published guest signal callback through `bionic_raise`, but it has not been built or run. Native `pthread_create` start callbacks and C11 thread start callbacks now use the same guest-aware callback adapter: registered guest code enters through `winand_guest_jit_call_begin`, retains its generation through return, and fails closed if admission fails; native host adapters retain direct invocation. `__cxa_finalize` also dispatches registered guest destructors through a generation lease, while preserving native destructor behavior. `dl_iterate_phdr` callbacks use the same adapter and fail closed if a guest callback cannot be admitted. A regression executes a published guest pthread start routine and checks its return value. A common typed callback adapter now also covers `__system_property_foreach`, `__system_property_read_callback`, `malloc_iterate`, `ftw`/`nftw`, `android_dlwarning`, and thread-local destructor callbacks. It preserves each callback's function-pointer ABI, keeps native callbacks on their direct host path, acquires a generation lease for guest callbacks, and cleans nested leases to the captured depth after SEH. The focused regression checks native invocation, guest-shadow invocation, lease-depth restoration, and fail-closed behavior after invalidation. Signal exception handlers may now redirect guest RIP to a verified instruction in the current generation or transfer the active lease to a separately published target generation; a regression exercises the cross-generation case. These new Windows regressions have not yet been built or run. Host-side JNI/JavaVM function-table calls in ART startup, software rendering, and input dispatch now use `GuestJniFunction`, which invokes each table entry through `InvokeGuestCodeEntry` and holds a generation lease across the call. `DestroyJavaVM` is also dispatched instead of being called as a raw stored pointer. A published callback regression exercises the table adapter and its null-entry fail-closed behavior, but has not yet been run on Windows. ART quick entrypoints and remaining ART-managed callback surfaces are still uncovered. Host-to-guest call admission now recognizes exact native import addresses registered by the owning ELF image: it pins the containing Windows module, returns the native entry directly without attempting ELF shadow lookup, and pushes a native call-depth frame so the module remains loaded through return and nested adapters/SEH depth cleanup remain LIFO. Guest CALL and tail-transfer APIs explicitly reject those native addresses because guest control-flow gateways, not host-call adapters, own guest-to-native transitions. Static function preparation lookup now uses a global ordered entry index instead of scanning every loaded ELF image; expired entries are removed during lookup and image teardown. The direct and nested native-entry regression is added but has not been built or run on Windows. Registered native imports passed to the generic Bionic callback adapter now use the same module-pinned host-call frame; only unregistered native callbacks retain the direct adapter path. Guest JIT source ranges now use an ordered interval index for logarithmic address classification and diagnostics; overlapping registrations are rejected, preventing ambiguous ownership, and exact unregistration preserves adjacent ranges. The regression checks overlap rejection and interior-address recognition but has not been run on Windows. |
| WUGE-010 Stale generations cannot receive new leases | 58% | Identity, generation, publication state, and instruction-entry boundaries are checked by the lease API. Acquired leases pin their shadow, and first-entry admission linearizes against generation-gate closure so a dormant lease cannot start after retirement. Cross-generation tail transfer enters the target generation before releasing the active generation. VFS regressions cover dormant-lease rejection after file mutation. Executable `munmap` and `mremap` shrink now retire the exact removed backing interval and revalidate the mapping after lock-dropping retirement; the new regressions remain unbuilt and unrun. Not every guest entry uses this API, so universal enforcement remains incomplete. |
| WUGE-011 Shadow code is not reclaimed while reachable | 40.2% | The Windows ELF lifetime regression verifies that private images stay pinned through pending TLS and pthread destructors. Participating lease owners retain shadows, including published Bionic JIT pthread-key callbacks and static callback execution. Guest CALL/RET keeps caller and callee shadows alive through return resolution. Dynamic cross-generation JMP replaces the active frame lease only after entering the target generation, preserving return reachability. Exact unmap/shrink retirement drops references for independently published removed ranges; any surviving published range or active lease continues to pin its shadow. ELF process entry now retains a root generation lease for the lifetime of the child process. Unregistered entries, other callbacks, Android exceptions, and stack-walk recovery remain uncovered; the process-entry change has not yet been built or runtime-tested. ELF initializers now resolve their guest entry through `winand_guest_jit_call_begin`, execute the returned immutable shadow entry under its generation lease, and end the lease on normal return. If an access violation or illegal instruction escapes, the SEH boundary restores the dispatcher depth captured before initializer entry, releasing the initializer and any nested leases without dropping an active caller generation. The same depth-scoped cleanup is used for guest signal callbacks; full thread-exit cleanup remains a separate operation. Dispatcher admission failure is reported as an initializer failure instead of falling back to direct execution. This path has not yet been built or runtime-tested. The common typed callback boundary now retains a lease for guest callbacks across property, allocator, filesystem-walk, loader-warning, and thread-local-destructor APIs, and its SEH path restores only the nested dispatcher depth. The host-to-guest `InvokeGuestCodeEntry` adapter now has the same scoped SEH cleanup, including JNI/JavaVM table calls, so a guest fault cannot strand nested leases while leaving an active caller lease untouched. Signal-handler redirection uses the existing tail-transfer primitive so the target generation is admitted before the prior active generation is released; the cross-generation regression is added but not yet run. Static FS/GS thunk metadata is owner-bound to the published shadow and is retired with it; static thunk bytes now share the shadow allocation, so retiring that owner also decommits its immutable thunk storage rather than leaving it in the process-wide thunk pool. Dynamic FS/GS helper slots now carry an owner identity and publication reservation: pending metadata protects a slot until its generation is published, and stale slots become reusable only after owner metadata is unregistered (which follows lease-safe shadow retirement). Slot writes are serialized per helper slot, and capacity reclamation reuses retired slots instead of permanently exhausting the process-wide 16 MiB thunk pool. The owner-registry regression now distinguishes pending registration from published dispatch eligibility; the Windows allocator/reclamation path has not yet been built or stress-tested. |
| WUGE-012 Guest instruction and ABI semantics are preserved | 38.3% | Tests exercise selected FS/GS MOV, arithmetic/logical read-modify-write, syscall, INT3, atomic, and ABI cases; new based/indexed FS/GS ADD/OR/AND/SUB/XOR classifier and thunk-byte regressions are added but not yet run on Windows. Dynamic CALL/RET tests cover guest stack updates, GS-based targets, return-PC mapping, and invalidation. Published-code execution tests verify indirect JMP within one generation and across two code objects; the cross-generation target returns through the unchanged root guest frame. Exceptions and broad differential/adversarial coverage remain missing. The new typed callback test checks exact callback ABI dispatch, native-path preservation, nested SEH lease cleanup, and fail-closed invalidation. Host-call admission now also handles exact registered native imports without manufacturing a guest lease; nested native frames retain the same call-depth cleanup contract, and guest-call APIs cannot accidentally place a native target on the guest stack. The generic callback adapter also routes registered native imports through this lifetime-pinned frame, including normal and SEH cleanup. The regression is added but not yet run. Native ELF import dispatch now preserves the SysV call-entry stack alignment and maps native returns directly to immutable caller-shadow continuations; the PLT tail-transfer path also retires the stub generation before entering the native target. Its direct-call and PLT regressions are added but not yet run. A new static-entry regression injects a guest `UD2` fault under an already active caller lease and checks that only the nested generation is cleaned up; the Windows test has not yet run. Static RDFSBASE callback, all-16-condition decoder, same-generation fallthrough, short-branch promotion after segment expansion, cross-generation Jcc/direct-JMP, and cross-generation signal-redirection regressions extend segment-state and control-transfer coverage. None of these newly added tests has yet been run on Windows. |
| WUGE-013 Runtime metadata remains correct | 27.5% (ART metadata: 0%) | Published shadow ranges retain source identity, backing offset, generation, and source-to-shadow mappings. ELF `.eh_frame` CIE/FDE programs are now retained per loaded image, including bundle-restored images reconstructed from mapped program headers, and copied into the static preparation path. For the supported personality-less `zR` subset, the translator rewrites CFI location transitions to shadow PCs and builds a self-contained synthetic `.eh_frame` CIE/FDE using absolute FDE addresses. The translator stages the record before publication; the publisher validates and installs it in the same transaction as the shadow, so no dispatchable shadow is visible before its unwind index. The FDE registry is weakly indexed by shadow start, resolved by `winand_guest_jit_find_unwind_info`, and removed with the owning shadow; `_Unwind_Find_FDE` now resolves translated PCs through that registry. CIE/FDE attachment validates record lengths, CIE back-references, shadow start, and published instruction length. Personality, LSDA, signal-frame, legacy `eh`, and non-empty FDE augmentation are deliberately rejected rather than silently dropped; those functions remain without synthesized shadow FDEs. Portable parser, rewrite, synthetic-FDE round-trip, unsupported-augmentation, and real stripped shared-object probes pass under Clang; parser tests also pass under ASan/UBSan. A Windows integration regression now probes a no-personality guest function and checks `_Unwind_Find_FDE`, but has not yet been run. The existing guest unwinder's full personality/LSDA execution path, complete exception propagation across host frames, ART CodeInfo, stack maps, safepoints, root locations, deoptimization, ART stack walking, and complete redirected-PC unwind metadata remain incomplete. |
| WUGE-014 Runtime adapters do not introduce independent translators | 52.6% | Prepared AOT, direct ELF, dynamic FS/GS operations, and the fixed-slot ELF FS adapter share the common classifier/emitter; AOT preparation, static WUGE translation, and dynamic publication share exact syscall classification and UD2 emission. The fixed-slot helper now validates its legacy record shape and delegates translation instead of generating machine code. The common typed callback adapter now routes multiple Bionic callback APIs without per-API translators; native ELF import targets are also registered by the common ELF loader and routed by the shared control-flow dispatcher rather than a separate translator; host-to-guest JNI/JavaVM entry calls use the same forced generation-aware dispatcher and depth-scoped fault cleanup; exact registered native imports use the same host-call adapter boundary with LIFO depth frames and module pinning rather than a parallel guest translator; static ELF FS/GS callbacks and external direct JMP/Jcc transfers use the same translator, control-flow registry, and owner-bound thunk publication as dynamic code. Syscall plan parsing and full-code admission remain adapter-specific; syscall trap registration is now owned by shared shadow publication. ART integration remains incomplete. Static ELF thunks now use owner-allocation storage while retaining the common semantic emitter; the reserved-arena regression is not yet run. Guest JIT range membership and diagnostic lookup share the same ordered interval registry rather than scanning a vector, and registration rejects overlapping ranges so adapters cannot disagree about ownership. |
| WUGE-015 AOT and runtime translation obey the same semantics | 42.1% | AOT preparation, static WUGE translation, and dynamic publication use the same syscall classifier and UD2 emitter; AOT preparation, static WUGE translation, and dynamic publication use the same FS/GS semantic classifier and emitter, with loader revalidation for prepared records. Static ELF callback FS/GS operations and direct/conditional control-flow transfers now pass through the shared semantic classifier/emitter. Prepared AOT control-flow records preserve the new direct-JMP/Jcc kinds, and runtime validation checks them against original executable ELF bytes. The added RDFSBASE and cross-generation Jcc regressions are intended to compare static/runtime results against guest state and branch semantics. Full instruction coverage, syscall publication equivalence for static callbacks, and a comprehensive cross-path equivalence suite are still missing. Static segment operations now share the same emitter while their thunk storage is allocated as part of the immutable owner shadow; the reserved-arena regression has not been run. |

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

Each guest ELF syscall is neutralized when its static code range is first
prepared, before the resulting shadow is published or entered. Guest ELF
syscall source bytes remain unchanged during image construction: the loader
validates the source-bound standalone and fused-site records but never writes
`UD2`, installs a CALL patch, or appends a per-image syscall bridge. The
verified `.winand-syscalls.elf` sidecar is retained for admission and
FIPS-shadow-integrity validation, but the mapped ELF uses the original source
image. When an initializer or other registered static entry is invoked, the
shared WUGE translator emits the `UD2` gateway in the immutable shadow and
registers that trap with the shadow's publication generation. Fused
`mov eax, nr; syscall` sequences therefore retain their original `mov` and
`SYSCALL` bytes in the source mapping; the translator preserves the `mov` and
replaces only the shadow `SYSCALL` with the gateway. The legacy snapshot
restore path still understands trap and dispatcher fixups emitted by older
bundles; new captures no longer create those per-image syscall patches.
Guest `dlopen` delegates to the active guest linker, i.e. the same loader.

The generation-bound shadow trap handler and the legacy restored bridge call
`winand_guest_raw_syscall` (Linux ABI numbers, arguments, `-errno` results,
RCX/R11 clobber semantics). Dynamic ART-compiled code is not covered: ART JIT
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

### Large-image registry complexity

Static ELF function registrations and executable source ranges are indexed by guest entry address, with a process-wide interval index for static code-range resolution. Published code ranges use an ordered backing-offset map rather than sorted-vector insertion, so publishing a method does not shift all previously published entries. Registration and exact callback lookup use ordered-map operations rather than repeatedly scanning every previously registered function. Thunk ranges are likewise indexed by start address; overlap checks inspect only neighboring intervals, PC lookup uses the predecessor interval, and owner-bound thunk activation/validation visits only that owner's indexed thunks. This avoids quadratic registry work when framework restore or large application images contribute tens of thousands of functions and thunks.

### Framework restore registration scaling

WFB1 framework and app restore keep precompiled CIE/FDE instruction bytes
file-backed in the verified metadata view. Live image registration installs
range descriptors and holds the view until unregister; ordinary ELF loading
still owns copies of its parsed CIE/FDE programs. Translating a shadow still
has to rewrite its CFI where supported.

Static ELF function/FDE ranges are registered in one batch per image rather than through one image-registry and mapping-registry transaction per function. The batch path stages immutable source snapshots, validates executable bounds and overlaps, and commits the per-image function index and global entry index only after source-range registration succeeds. Function lookup entries are published only after source-range registration succeeds, so a failed source transaction never exposes a partially registered batch. The single-function API delegates to the batch API, preserving existing callers.

Initializer-fault diagnostics now preserve the exception `CONTEXT`, access kind/address, and up to 16 bytes at the faulting shadow PC. The loader reports the guest/source generation mapping alongside the register state, so an illegal instruction or access violation can be investigated without first reproducing the fault under a debugger. This is diagnostic evidence only; it does not change exception handling or claim to repair the current `libc++.so` initializer fault.

When diagnosing slow framework restoration, set `WINAND_PROFILE_ELF_PHASES=1`. The restore path reports slow individual images, allocation and segment payload sizes, static function/range counts, and separate unwind parsing and registration durations. The 134-second restore observed on 2026-12-22 has not yet been attributed to one phase; this optimization reduces per-entry registration overhead but does not claim that the full delay is fixed. The `libc++.so` initializer fault remains a separate execution failure.

## Framework snapshot restore: protection-range construction

Snapshot restoration reconstructs each image's page protections from its
ordered segment list. Segment ranges are page-rounded, and later segment
entries retain the existing last-range-wins behavior when page-rounded ranges
overlap. Gaps across the complete reserved image allocation are explicitly
restored to `PAGE_NOACCESS`.

The restore path now resolves these protections with a boundary-event sweep.
Its temporary storage and work are proportional to the number of segment
ranges and resulting protection runs, rather than to the number of pages in
the image's reserved virtual-address span. This matters for sparse ELF images:
a large reservation can contain relatively few committed PT_LOAD ranges.

With `WINAND_PROFILE_ELF_PHASES=1`, restore profiling aggregates per-image
allocation, payload copy, fixup, symbol-index, protection, and registration
times under a mutex because bundle restoration constructs images concurrently.
Images taking at least 100 ms also emit an individual record containing the
allocation span, segment payload, segment/fixup/function/FDE counts, and number
of protection runs. These measurements identify expensive restore phases;
they do not themselves establish that a restore regression is fixed.

## Locked FS/GS compare-exchange width coverage

The shared segment translator handles locked memory `CMPXCHG` at 8-, 16-,
32-, and 64-bit operand widths. The decoded source register and operand width
are retained in the semantic record; emission selects the byte or non-byte
opcode, operand-size prefix, and REX.W/REX.R/REX.B fields independently. The
host instruction retains the LOCK prefix, so the memory update remains one
hardware atomic operation. Legacy high-byte source-register encodings are
rejected rather than silently reinterpreted under a required REX prefix. This
extends the previously supported locked dword form; it does not claim general
atomic-instruction coverage (for example, XADD and bit-test-and-modify remain
separate work).
