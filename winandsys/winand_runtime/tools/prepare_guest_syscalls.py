"""Prepare x86-64 ELF syscall traps without changing the original libraries."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile

KIND = "guest-syscall-image"
VERSION = 1
MANIFEST_SUFFIX = ".winand-syscalls.json"
IMAGE_SUFFIX = ".winand-syscalls.elf"
SYSCALL = b"\x0f\x05"
TRAP = b"\x0f\x0b"


def digest(image):
    return hashlib.sha256(image).hexdigest()


def rewrite_syscalls(image, segments, sites):
    """Replace only decoder-confirmed, file-backed executable instructions."""
    translated = bytearray(image)
    previous_end = 0
    offsets = set()
    for site in sites:
        address, offset = site["address"], site["offset"]
        if (address < previous_end or site["bytes"] != SYSCALL.hex() or
                offset < 0 or offset + len(SYSCALL) > len(image) or
                not any(start <= address and address + len(SYSCALL) <= end and
                        offset == base + address - start
                        for start, end, base in segments) or
                image[offset:offset + len(SYSCALL)] != SYSCALL or
                any(index in offsets for index in range(offset, offset + len(SYSCALL)))):
            raise ValueError(f"invalid guest syscall site at {address:#x}")
        translated[offset:offset + len(SYSCALL)] = TRAP
        offsets.update(range(offset, offset + len(SYSCALL)))
        previous_end = address + len(SYSCALL)
    return bytes(translated)


def publish(path, image, translated, sites, decoder):
    manifest = path.with_name(path.name + MANIFEST_SUFFIX)
    executable = path.with_name(path.name + IMAGE_SUFFIX)
    plan = {"kind": KIND, "version": VERSION, "sha256": digest(image),
            "translated_sha256": digest(translated), "decoder": decoder,
            "syscalls": sites}
    # Publish the manifest last. A reader encountering a partial update must
    # reject it rather than silently falling back to unprepared execution.
    with tempfile.TemporaryDirectory(dir=path.parent) as directory:
        temporary = Path(directory) / "image.elf"
        if sites:
            temporary.write_bytes(translated)
            temporary.replace(executable)
        else:
            executable.unlink(missing_ok=True)
        temporary = Path(directory) / "manifest.json"
        temporary.write_text(json.dumps(plan, indent=2) + "\n", encoding="utf-8")
        temporary.replace(manifest)


def prepare(paths, objdump):
    from plan_guest_gs import analyze, executable_segments
    from plan_guest_fs import NORMALIZED, normalize_symbol_indices

    decoder = subprocess.check_output([objdump, "--version"], text=True).strip()
    files = traps = 0
    # Identical staged copies need only one disassembly.
    known = {}
    for path in paths:
        image = path.read_bytes()
        if (len(image) < 64 or image[:7] != b"\x7fELF\x02\x01\x01" or
                image[16:20] != b"\x03\x00\x3e\x00"):
            continue
        key = digest(image)
        if key not in known:
            try:
                segments = executable_segments(image)
            except ValueError as error:
                if str(error) != "ELF has no executable file-backed segments":
                    raise
                segments = []
            sites = []
            used_decoder = decoder
            if any(SYSCALL in image[offset:offset + end - start]
                   for start, end, offset in segments):
                print(f"Guest syscalls: decoding {path}", flush=True)
                with tempfile.TemporaryDirectory() as directory:
                    snapshot = Path(directory) / "image.so"
                    snapshot.write_bytes(image)
                    try:
                        _, sites = analyze(objdump, snapshot, image, segments, key)
                    except subprocess.CalledProcessError:
                        # Existing FS planner repairs stripped Rust symbol metadata
                        # in a decoder-only copy. Retry only if that repair is safe.
                        repaired = normalize_symbol_indices(image, segments)
                        if repaired is None:
                            raise
                        normalized, count = repaired
                        snapshot.write_bytes(normalized)
                        print(f"Guest syscalls: normalized {count} symbol section references for {path}",
                              flush=True)
                        _, sites = analyze(objdump, snapshot, image, segments, key)
                        used_decoder += NORMALIZED
            known[key] = segments, sites, used_decoder
        else:
            # The digest identifies the same ELF, including its segment table.
            segments, sites, used_decoder = known[key]
        translated = rewrite_syscalls(image, segments, sites)
        publish(path, image, translated, sites, used_decoder)
        files += 1
        traps += len(sites)
    if not files:
        raise ValueError("no x86-64 ELF shared objects found")
    print(f"Guest syscalls: {files} libraries prepared, {traps} traps", flush=True)


def main():
    from plan_guest_fs import collect_paths

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--objdump", default="llvm-objdump")
    args = parser.parse_args()
    try:
        prepare(collect_paths(args.paths), args.objdump)
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
