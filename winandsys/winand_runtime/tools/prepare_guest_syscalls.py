"""Syscall artifact helpers for APK and FIPS preparation."""

import hashlib
import json
from pathlib import Path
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
