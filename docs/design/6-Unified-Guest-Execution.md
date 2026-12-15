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

- `mmap` establishing an executable mapping publishes generation 1.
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

## Status

| Phase | Capability | Status |
| --- | --- | --- |
| 1 | TEB TLS anchor + `GuestThreadState` | Implemented (this change) |
| 2 | Guest FS/GS bases in `GuestThreadState` | Implemented (this change) |
| 3 | Thunks resolve via TEB anchor | Implemented: runtime FS thunks use the anchor when the probe-validated fast path is active (`BuildGuestFsAnchorPatch`, with the `fs:0` elision); AOT-prepared plans are now **WATLS003** (117-byte records, anchor fixup + flags; loader still accepts WATLS002 vector plans). Anchor plans fail loudly at load when the fast path is unavailable on the loading host |
| 4 | Unified syscall gateway | Implemented previously; audited in this change (see below) |
| 5–6 | Executable-memory generations | Implemented (`winand_guest_exec_generation`/`..._range_generation`): bumped on mmap publish (incl. ART memfd tail split), mprotect exec transitions, munmap (incl. partial splits), mremap shrink/grow/move, `MADV_DONTNEED` zero-fill, and `msync(MS_INVALIDATE)`. Plain writes through a permanently writable alias do not bump yet — no current consumer translates JIT output, so there is nothing to invalidate |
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
