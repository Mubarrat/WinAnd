# Ahead-of-time native translation

## Status and scope

WinAnd executes x86-64 Android ELF code in a native Windows process. The ELF
loader resolves imports, performs relocations, and maps executable segments.
Android and Windows do not have the same syscall ABI or thread segment
layout. The existing loader replaces decoded Linux `syscall` instructions
with `ud2`, registers their addresses for the guest syscall handler, and
emits thunks for supported guest FS and GS instructions.

The first implementation increment moves syscall opcode rewriting to an
explicit offline preparation step. The second increment compiles supported
FS and GS plans into thunk templates.
It does not implement APK native-library preparation or a strict prepared-only
launch mode. The existing runtime translation path remains compatible.

## Prepared syscall images

`winand_guest_syscall_images` prepares the staged `system` and `bin/android`
roots when present in the configured staging target. The Python tool can
also take an explicit trusted ELF or directory. The original file is never
rewritten. The decoder examines a snapshot of the hashed file. Only decoded
`syscall` instructions in executable, file-backed ELF segments can become
`ud2`; a raw byte search is used only to avoid unnecessary disassembly.

For each eligible `library.so` the tool publishes:

- `library.so.winand-syscalls.json`: format kind, version, decoder identity,
  original SHA-256, translated SHA-256, and decoded syscall records.
- `library.so.winand-syscalls.elf`: a same-size copy with the trap opcodes.
  Libraries with no decoded syscalls need only the manifest; their hashes
  are equal and no executable copy is written.

The manifest is published last. Each file is replaced atomically, but a
pair is not a transactional update. A launch racing preparation can fail
integrity verification. Do not prepare and launch the same staging tree
concurrently. Preparation currently rechecks all inputs when invoked. If LLVM rejects stripped
symbol section metadata, the syscall tool retries using the FS planner's
conservative normalization in the decoder-only snapshot. The original file
and byte verification remain unchanged.

The ART bridge verifies the manifest's original and translated hashes,
checks the syscall addresses against any existing nonempty syscall plan,
verifies that only the declared syscall opcode bytes changed, and selects
the prepared image. The ELF loader verifies the `ud2` at each
registered site, performs ordinary relocation, and registers the trap. It
does not rewrite a prepared syscall instruction. The existing guest syscall
handler still performs Linux ABI dispatch when an instruction executes.

An absent manifest and absent prepared image retain legacy behavior. An
orphan image, missing required image, stale original digest, bad prepared
digest, incompatible manifest, or unexpected opcode fails loading. Existing
GS and FS plan digests are verified against the original file, not the
modified copy. The syscall artifact does not replace the required ART GS
plan or the existing FS recovery mechanisms.

The disassembly-based preparation is not a proof that every executable
byte is reachable code or that all runtime-generated instructions have been
identified. Guest JIT code and self-modifying code need separate treatment.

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

## FS and GS translation

The legacy FS/GS loading path generates thunks in a reserved executable region
of the mapped image. The Windows static TLS index and guest base offset are
obtained from the loaded host module; they cannot be hardcoded into a
portable prepared artifact. Existing supported instruction forms must keep
their semantics, flags, register preservation, stack behavior, and original
continuation addresses.

The `winand_guest_tls_templates` target runs the existing FS planner and
compiles available GS and FS plans. The `.winand-tls.json` sidecar binds the
original ELF SHA-256 to a SHA-256 of the template record payload. Records
contain exact instruction bytes, replacement branches, thunk bytes, virtual
addresses, and two displacement fixup offsets. Templates use the loader's
4 KiB page layout and 64-byte thunk slots. The loader checks the original
bytes, record order, addresses, bounds, hash, and fixup positions before
copying the templates and binding the host TLS layout. Existing ELF
relocations and final RX protection still apply. No instruction decoding or
thunk synthesis takes place in the prepared path. Branch bytes are copied at
load time, not stored in the prepared syscall ELF.

The compiler supports the existing fixed FS loads and existing GS emitter
forms, not arbitrary segment access. Other FS instructions still use the
existing recovery mechanism. GS discovery remains limited to supplied GS
plans, including ART and the sanitizer; absent templates retain the legacy
path. An unsupported GS instruction in a supplied plan fails preparation.
This is not yet a complete translation-free startup guarantee. The local
hashes are corruption checks, not authentication of executable templates.

## Package integration (planned)

| Launch path | Intended preparation time |
| --- | --- |
| AOSP system libraries and bundled guest libraries | System preparation/build |
| `winand app build` | Package build, including supported native APK entries |
| `winand app install` and updates | Install/build transaction before publishing |
| Normal prepared executable launch | Verify, map, relocate, bind fixups and register |
| `winand app run` | Prepare application-native libraries on demand; reuse prepared system libraries |

Package preparation needs native-library discovery for split APKs, the
selected ABI, archive validation, storage/overlay versioning and a loader
path for native libraries. The current patch does not change the package
format or app launch/installation behavior.

## Debugging and verification

Syscall rewriting preserves ELF size, symbol addresses, program headers,
and the original host path published by the ELF debug mapping. A debugger
can see `ud2` in the loaded image where the original symbol file shows
`syscall`. The runtime handles only registered guest trap addresses; other
illegal instructions must retain their normal exception behavior.

Run the Python preparation unit tests through CTest. The prepared TLS fixture
checks GS access and FS access after a simulated FS reset, and rejects an
invalid fixup. The ELF execution
fixture checks both the existing syscall rewriting path and prepared
`ud2` dispatch, including rejection of unmodified instructions in prepared
mode. A Windows build, real staged AOSP preparation, and an adapter-owned
ART launch are required to validate integration. No runtime speedup or
successful Activity launch is implied by the format change.
