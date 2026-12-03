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
A third increment provides standalone preparation and verification for native
libraries in explicit APK sets. CLI packaging embeds syscall artifacts for app libraries. Loading the resulting
application libraries is not connected yet. A strict prepared-only launch
mode is still planned. Explicit BoringCrypto integrity preparation additionally
supports verified expected-hash adjustment before ELF initializers. The existing
runtime translation path remains compatible.

## Combined staged preparation

The AOSP staging target prepares and verifies syscall images, FS/GS plans,
and TLS templates for x86-64 shared objects in the private extracted tree.
It preflights each stock libcrypto.so against its original embedded digest
and derives a separate integrity sidecar from the verified translated bytes.
If stock preparation fails, the existing published system tree stays in place.
The convenience copies in bin/android receive the matching sidecars.
Unsupported forms fail preparation. The loader still binds Windows TLS
displacements at load time. See the [staging guide](../../winand/SUPPORT.md#aosp-image-staging)
for tool and layout configuration.
APK EXE builds now embed syscall artifacts. Direct-run translation and runtime consumption of the embedded artifacts remain open.

## Performance findings and proposed work

The Breezy Weather Debug DAP comparison measured these totals across 296
plan reads.

| Phase | JSON | Packed |
| --- | ---: | ---: |
| File open and mapping | 0.08 s | 2.32 s |
| Decoding and JSON parsing | 125.85 s | 3.78 s |
| CNG SHA-256 | 0.11 s | 0.17 s |
| Remaining validation | 53.21 s | 19.61 s |
| Total | 179.25 s | 25.89 s |

The residual timer includes work beyond bounds and sortedness checks, such as
record materialization. Profile those operations before choosing an optimization.
These measurements do not isolate the TLS displacement writes.

The ART bridge now discovers the `DT_NEEDED` graph before mapping and relocates
independent libraries in dependency-depth waves. A wave uses a bounded pool of
up to eight workers, limited by the host's reported hardware concurrency.
Unresolved-import audit mode stays serial because it collects shared reports.
The loader publishes each completed wave before starting its dependents, then
runs ELF initializers sequentially in dependency-first order. Mapping failure
removes images already published from that graph before returning the error.
The adapter's structured `elf.dependency_graph.mapped` event records image,
wave, worker-limit, and mapping-time details; `WINAND_PROFILE_ELF=1` also prints
mapping and initializer microseconds. This establishes parallel loading, but a
successful Breezy Weather run and a comparable before/after measurement have
not yet verified a speedup.

- **Offline SIMD scanning.** Benchmark AVX2 candidate filtering in file-backed
  executable ranges against the existing scanner and decoder. Prefix bytes
  can occur inside operands or data. Only decoded instructions at confirmed
  boundaries may create patch records. Keep a scalar path for unsupported CPUs.
- **Parallel plan verification.** Measure a bounded worker pool for independent
  sidecar reads, hashing, and record validation. Publish results in loader order
  and retain the existing integrity checks.
- **Parallel ELF mapping.** Implemented in the ART bridge as graph discovery,
  dependency-depth mapping waves, and sequential dependency-first
  initialization. Remaining verification is a successful real-ART launch and
  a before/after timing comparison. Cycles are rejected during graph discovery;
  per-image import lookup remains limited to that image's declared dependency
  scope, and TLS registration is synchronized by the Bionic TLS registry.

SIMD scanning remains a proposal. Parallel ELF loading is implemented, but no
speedup estimate has been verified yet.

## Prepared syscall images

`winand app build` prepares syscall artifacts automatically for x86-64 APK
libraries. It writes derived records under `.winand/prepared/` in the existing
`WINANDEX` expansion section and binds each manifest to its source ELF, derived
ELF, and outer package hashes. Build and EXE update both use the same writer.
The CLI locates LLVM objdump through `PATH` or `WINAND_LLVM_OBJDUMP` when a
library has candidate syscall bytes. Runtime consumption of these new records
and automatic APK FS/GS preparation remain open. The original file is never
rewritten. The decoder examines a snapshot of the hashed file. Only decoded
`syscall` instructions in executable, file-backed ELF segments can become
`ud2`; a raw byte search is used only to avoid unnecessary disassembly.

For staged runtime libraries, the preparation tools publish adjacent files:

- `library.so.winand-syscalls.json`: format kind, version, decoder identity,
  original SHA-256, translated SHA-256, and decoded syscall records.
- `library.so.winand-syscalls.elf`: a same-size copy with the trap opcodes.
  Libraries with no decoded syscalls need only the manifest; their hashes
  are equal and no executable copy is written.

The manifest is published last. Each file is replaced atomically, but a
pair is not a transactional update. A launch racing preparation can fail
integrity verification. Do not prepare and launch the same staging tree
concurrently. Preparation currently rechecks all inputs when invoked. If LLVM rejects stripped
symbol section metadata, the syscall tool retries using conservative
symbol-index normalization in the decoder-only snapshot. The original file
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

The combined preparation tool runs the FS planner and compiles GS and FS
plans into TLS templates. The `.winand-tls.json` sidecar binds the
original ELF SHA-256 to a SHA-256 of the template record payload. Records
contain exact instruction bytes, replacement branches, thunk bytes, virtual
addresses, and two displacement fixup offsets. Templates use the loader's
4 KiB page layout and 64-byte thunk slots. The loader checks the original
bytes, record order, addresses, bounds, hash, and fixup positions before
copying the templates and binding the host TLS layout. Existing ELF
relocations and final RX protection still apply. No instruction decoding or
thunk synthesis takes place in the prepared path. Branch bytes are copied at
load time, not stored in the prepared syscall ELF.

Debug builds optimize the shared JSON parser, which copies unescaped spans
in bulk when reading the template payload and instruction records. Loading
still verifies all source and template digests, validates patch records, and
binds the two host-dependent TLS displacements. The loader maps JSON sidecars
and reuses the original ELF's SHA-256 across its manifests during a single
load. An empty syscall plan reuses that verified byte view. When a separate
syscall image exists, the loader verifies its hash and compares the bytes
between every declared change.

Stock preparation also emits a `WATLS001` binary plan. The little-endian
header contains record counts and SHA-256 digests of the source ELF, the GS,
FS, TLS and syscall JSON inputs, and the binary payload. A zero digest marks
absent optional JSON inputs in older staging trees. The payload contains
the same fixed-width TLS records followed by syscall addresses. The loader
checks lengths and digests before interpreting the mapped payload and still
validates the patch bytes and binds host TLS slots. Existing staged trees can
pack complete, verified plan sets with
`prepare_guest_tls.py --pack-existing <paths>`. Libraries without a binary plan
use the JSON path.

The runtime represents each 115-byte TLS record with inline fixed-size buffers
for its 15-byte source/replacement instructions and 64-byte thunk. Reading a
packed plan therefore does not allocate three heap buffers per record. The
loader checks each GS and FS address sequence in order and merges the two
sequences to reject overlaps in linear time, without a temporary range vector
or sort. The `WATLS001` format and its digests are unchanged. This is an
allocation and validation-work reduction; a full Breezy Weather comparison has
not yet measured its end-to-end effect.

The compiler supports the existing fixed FS loads and existing GS emitter
forms, not arbitrary segment access. Other FS instructions still use the
existing recovery mechanism. GS discovery remains limited to supplied GS
plans, including ART and the sanitizer; absent templates retain the legacy
path. An unsupported GS instruction in a supplied plan fails preparation.
This is not yet a complete translation-free startup guarantee. The local
hashes are corruption checks, not authentication of executable templates.

SIMD prefix scanning is not used to classify segment-override instructions.
Prefix bytes can occur inside immediates or displacements, so the existing
instruction decoder remains authoritative. ART dependency mapping and
relocation use the explicit dependency graph described above; ELF initializers
remain sequential. The dependency graph load path is not yet verified against
a successful full ART launch, and its speedup is unmeasured.

## APK native-library preparation (standalone)

`winandsys/winand_runtime/tools/prepare_apk_native.py` accepts a base APK and
explicit split APKs in package order. It selects `lib/x86_64/*.so`, snapshots
the original APKs, validates archive entry names, local member headers,
compression and size budgets, and ELF type, machine and SONAME. Duplicate
native filenames or SONAMEs (including case-insensitive collisions), nested
packages, encrypted entries and ZIP symlinks are rejected. A set with no
native libraries is valid; a set with only another native ABI is rejected.
Selected members are read to completion and checked by the ZIP reader. The
script does not authenticate Android signatures or validate split identity,
APK manifest semantics, or CRCs of unselected member contents.

```powershell
python winandsys/winand_runtime/tools/prepare_apk_native.py base.apk split_config.x86_64.apk --out-dir prepared-native
python winandsys/winand_runtime/tools/prepare_apk_native.py base.apk split_config.x86_64.apk --out-dir prepared-native --verify
```

The tool invokes LLVM objdump and reuses the existing GS/FS analyzers, syscall
rewriter and TLS template compiler. Unlike the staged FS negative filter, it
decodes executable libraries even if there are no fixed-load candidates.
Unsupported decoded FS or GS forms fail the generation. This is static
coverage only, not a proof of complete instruction discovery or runtime
compatibility.

`winand-native.json` identifies the ordered source APKs by name, size and
SHA-256, the selected ABI, decoder and sidecar format versions, and each
library by source package index, archive entry, filename, SONAME and original
ELF SHA-256. The `lib` directory holds unchanged extracted ELF bytes and
the existing syscall, FS, GS and TLS sidecar formats, with a hash for each
derived artifact. The source APKs are never rewritten. The tool limits each
APK to 2 GiB, total source bytes and expanded entry sizes to 4 GiB each,
entries to 200,000, individual native libraries to 256 MiB, other entries
to 512 MiB and expansion ratio to 200 for entries above 16 MiB.

Preparation uses a private staging directory on the destination filesystem,
verifies the resulting generation, and renames the complete directory into
place. The destination must not already exist; prepare a new generation for
an update. Verification snapshots and re-extracts the selected original APK
entries, checks the manifest and artifact hashes, and checks the translated
bytes and TLS templates against the recorded source sites without invoking
the disassembler. The verifier is an offline tool, not a runtime trust
boundary. Hashes and local plans are not publisher authentication, and guest
self-integrity remains a separate concern. The BoringCrypto preparation below
currently targets explicit staged ELFs, not automatic APK integration.

The CTest ELF execution fixture uses Clang and LLD when available. APK preparation still needs a C++ integration test through the actual launch paths.

## BoringCrypto expected integrity hash (explicit preparation)

Android BoringCrypto uses its own HMAC-SHA256 over the module's linker-defined
text range and, in shared-library builds, a separate read-only data range.
The shared form includes the little-endian 64-bit length before each range.
See the upstream [integrity check](https://boringssl.googlesource.com/boringssl/+/refs/heads/fips-20260604/crypto/fipsmodule/bcm.cc)
and [build-time hash injector](https://boringssl.googlesource.com/boringssl/+/refs/heads/fips-20260604/util/fipstools/inject_hash/inject_hash.go).
The normal whole-file SHA-256 manifest is not this guest self-integrity value.

For each explicitly selected compatible x86-64 `libcrypto.so`, use:

```powershell
python winandsys/winand_runtime/tools/prepare_guest_fips.py <libcrypto.so> --prepare --objdump <llvm-objdump>
python winandsys/winand_runtime/tools/prepare_guest_fips.py <libcrypto.so> --verify
```

The `--prepare` option runs full syscall/FS/GS analysis and TLS preparation
for those files. Without that option, the tool consumes existing complete
adjacent plans. Several ELF paths can be passed in one invocation. The
original module must pass its own embedded expected digest before new
artifacts are published. The tool projects only verified syscall opcode
and TLS branch changes; thunks and host-specific TLS fixups lie outside the
protected original ranges. It writes `.winand-fips.json` with the original
file SHA-256, exact linker symbol addresses, old and new expected HMAC,
and SHA-256 of each of the four translation manifests. No source file is
modified. Unsupported or incomplete instruction forms are rejected rather
than silently accepted.

Unstripped ELF symbols can be read directly. For stripped libraries, pass
`--layout <layout.json>` or `--layout-dir <directory>` (files named by the
original ELF SHA-256 plus `.json`). Each layout is a JSON object with `sha256`
and `symbols`, an object of integer ELF virtual addresses for
`BORINGSSL_bcm_text_start`, `BORINGSSL_bcm_text_end`, and
`BORINGSSL_bcm_text_hash`, plus `BORINGSSL_bcm_rodata_start` and
`BORINGSSL_bcm_rodata_end` for the shared-library form. Obtain explicit layouts from the matching
unstripped build or linker map. When the range symbols are exported but the
digest symbol is hidden, preparation can resolve the digest through the
exported x86-64 `FIPS_module_hash` accessor. It accepts the eight-byte
RIP-relative address load and return form and still verifies the original HMAC
before translation. Layout and original digest mismatches are fatal. Older
or different integrity algorithms, mutable/relocated protected ranges and
missing layouts are not supported.

Run `prepare_guest_fips.py <ELF paths> --prepare --objdump <llvm-objdump>`
after syscall and TLS preparation. Pass `--layout-dir <directory>` when
matching source-bound layouts are needed. If any
translation plan is regenerated, rerun the FIPS preparation. Do not prepare
and launch the same staging tree concurrently; the manifest is published
last, but the separate sidecars are not a single atomic generation.

The ART bridge consumes the adjacent GS, FS, syscall and TLS manifests,
checks the integrity sidecar's source and plan digests, independently
verifies the original and projected BoringCrypto HMAC using Windows CNG,
and places only the new expected digest into a private executable copy.
The normal ELF loader maps and relocates that copy, applies the prepared TLS
branches and binds thunk fixups, protects memory and runs the unmodified
BoringCrypto self-test. There is no recomputation from arbitrary mapped
memory, no self-test bypass and no alteration of the original APK or APEX.
An absent FIPS sidecar retains the original behavior; a stale or invalid
sidecar fails loading. Prepared FIPS libraries require complete TLS plans.

**This is a WinAnd compatibility mechanism, not FIPS certification.** A
translated module is not the original validated BoringCrypto build. The
original and translated HMACs and local manifest do not establish publisher
authentication. The Windows C++ CTest target winand_runtime.guest_fips_patch
calls the same CNG HMAC implementation as the ART bridge. It checks the
original and translated digests against fixed test vectors, verifies the
expected-byte update, and rejects malformed or conflicting patch inputs.
Constructor execution still requires an ART launch with a matching
BoringCrypto layout.

## Package integration (planned)

| Launch path | Intended preparation time |
| --- | --- |
| AOSP system libraries and bundled guest libraries | System preparation/build |
| `winand app build` | Package build, including supported native APK entries |
| `winand app install` and updates | Install/build transaction before publishing |
| Normal prepared executable launch | Verify, map, relocate, bind fixups and register |
| `winand app run` | Prepare application-native libraries on demand; reuse prepared system libraries |

Remaining integration needs package-builder invocation, split identity and
trust policy, storage/overlay versioning, runtime consumption and dependency
resolution for application libraries, application class-loader integration,
and prepared-only launch policy. The standalone tool does not change the
package format or app launch/installation behavior.

## Debugging and verification

Syscall rewriting preserves ELF size, symbol addresses, program headers,
and the original host path published by the ELF debug mapping. A debugger
can see `ud2` in the loaded image where the original symbol file shows
`syscall`. The runtime handles only registered guest trap addresses; other
illegal instructions must retain their normal exception behavior.

The C++ prepared TLS fixture
checks GS access and FS access after a simulated FS reset, and rejects an
invalid fixup. The ELF execution
fixture checks both the existing syscall rewriting path and prepared
`ud2` dispatch, including rejection of unmodified instructions in prepared
mode. A Windows build, real staged AOSP preparation, and an adapter-owned
ART launch are required to validate integration. No runtime speedup or
successful Activity launch is implied by the format change.
