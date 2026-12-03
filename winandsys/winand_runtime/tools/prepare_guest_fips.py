"""Prepare an expected BoringCrypto integrity hash for verified AOT changes.

This is a compatibility artifact, not a FIPS validation or a way to accept a
module whose original integrity test fails. Never change the original ELF.
"""

import argparse
import hashlib
import hmac
import json
from pathlib import Path
import struct
import subprocess

import plan_guest_fs as fs
import plan_guest_gs as gs
import prepare_guest_syscalls as syscalls
import prepare_guest_tls as tls

KIND = "guest-boringcrypto-integrity"
VERSION = 1
SUFFIX = ".winand-fips.json"
HASH_SIZE = 32
SYMBOLS = ("BORINGSSL_bcm_text_start", "BORINGSSL_bcm_text_end",
           "BORINGSSL_bcm_text_hash", "BORINGSSL_bcm_rodata_start",
           "BORINGSSL_bcm_rodata_end")


def file_range(image, address, size, executable=False):
    # Relocations in WinAnd are restricted to writable load segments. Reject
    # mutable or ambiguous hash ranges, including memory-only segment tails.
    header = gs.ELF_HEADER.unpack_from(image)
    phoff, phsize, phnum = header[5], header[9], header[10]
    if (image[:7] != b"\x7fELF\x02\x01\x01" or header[1:3] != (3, 62) or
            phsize != gs.PROGRAM_HEADER.size or phoff + phsize * phnum > len(image) or
            address < 0 or size <= 0):
        raise ValueError("invalid BoringCrypto ELF range")
    matches = []
    for index in range(phnum):
        kind, flags, offset, start, _, extent, memory, _ = gs.PROGRAM_HEADER.unpack_from(
            image, phoff + index * phsize)
        if kind != 1:
            continue
        if offset + extent > len(image) or extent > memory:
            raise ValueError("invalid ELF load segment")
        if start <= address and address + size <= start + extent:
            if not flags & 4 or flags & 2 or (executable and not flags & 1):
                raise ValueError("BoringCrypto hash range must be immutable and file-backed")
            matches.append(offset + address - start)
    if len(matches) != 1:
        raise ValueError("ambiguous or unmapped BoringCrypto range")
    return matches[0], matches[0] + size


def symbols(image):
    """Read the linker symbols and resolve the exported digest accessor if needed."""
    shoff = struct.unpack_from("<Q", image, 40)[0]
    shsize, shnum = struct.unpack_from("<HH", image, 58)
    if not shnum or shsize != fs.SECTION_HEADER.size or shoff + shsize * shnum > len(image):
        raise ValueError("BoringCrypto symbol table unavailable; supply a source-bound layout")
    sections = [fs.SECTION_HEADER.unpack_from(image, shoff + i * shsize) for i in range(shnum)]
    found = {}
    accessor = None
    names = {name.encode("ascii"): name for name in SYMBOLS}
    for section in sections:
        _, kind, _, _, offset, size, link, _, _, entsize = section
        if kind not in (2, 11):
            continue
        if (entsize != fs.SYMBOL.size or size % entsize or offset + size > len(image) or
                link >= shnum or sections[link][1] != 3):
            raise ValueError("invalid ELF symbol table")
        start, length = sections[link][4:6]
        if start + length > len(image):
            raise ValueError("invalid ELF symbol strings")
        strings = image[start:start + length]
        for pos in range(offset, offset + size, entsize):
            name_offset, info, _, index, address, extent = fs.SYMBOL.unpack_from(image, pos)
            end = strings.find(b"\0", name_offset)
            if end < 0:
                raise ValueError("invalid ELF symbol name")
            if index == 0:
                continue
            raw_name = strings[name_offset:end]
            if raw_name == b"FIPS_module_hash" and info & 15 == 2:
                entry = (address, extent)
                if accessor is not None and accessor != entry:
                    raise ValueError("ambiguous BoringCrypto digest accessor")
                accessor = entry
            name = names.get(raw_name)
            if name is not None:
                if name == SYMBOLS[2] and extent not in (0, HASH_SIZE):
                    raise ValueError("unsupported BoringCrypto digest size")
                if found.setdefault(name, address) != address:
                    raise ValueError("ambiguous BoringCrypto symbol")
    if SYMBOLS[2] not in found and accessor is not None:
        address, size = accessor
        if size == 8:
            start, end = file_range(image, address, size, True)
            code = image[start:end]
            # FIPS_module_hash returns the expected digest pointer. Accept only
            # the exact x86-64 LEA disp32(%rip), %rax; RET implementation.
            # check_original still independently verifies the pointed-to digest.
            if code[:3] == b"\x48\x8d\x05" and code[-1:] == b"\xc3":
                found[SYMBOLS[2]] = address + 7 + struct.unpack_from("<i", code, 3)[0]
    if not all(name in found for name in SYMBOLS[:3]):
        raise ValueError("BoringCrypto linker symbols unavailable; supply a source-bound layout")
    return found


def module_layout(image, layout=None):
    source = syscalls.digest(image)
    if layout is None:
        values = symbols(image)
    else:
        if layout.get("sha256") != source or not isinstance(layout.get("symbols"), dict):
            raise ValueError("BoringCrypto layout does not match original ELF")
        values = layout["symbols"]
    if (not all(name in values for name in SYMBOLS[:3]) or
            any(name not in SYMBOLS or type(value) is not int or not 0 <= value < tls.LIMIT
                for name, value in values.items()) or
            ((SYMBOLS[3] in values) != (SYMBOLS[4] in values))):
        raise ValueError("invalid BoringCrypto layout")
    text_start, text_end, expected_address = (values[name] for name in SYMBOLS[:3])
    ranges = [file_range(image, text_start, text_end - text_start, True)]
    if SYMBOLS[3] in values:
        start, end = (values[name] for name in SYMBOLS[3:])
        ranges.append(file_range(image, start, end - start))
    expected = file_range(image, expected_address, HASH_SIZE)
    ordered = sorted([*ranges, expected])
    if any(left[1] > right[0] for left, right in zip(ordered, ordered[1:])):
        raise ValueError("overlapping BoringCrypto integrity ranges")
    return values, ranges, expected


def module_hmac(image, ranges):
    mac = hmac.new(bytes(64), digestmod=hashlib.sha256)
    for start, end in ranges:
        if len(ranges) == 2:
            mac.update(struct.pack("<Q", end - start))
        mac.update(memoryview(image)[start:end])
    return mac.digest()


def read_plan(path, suffix):
    return json.loads(path.with_name(path.name + suffix).read_text(encoding="utf-8"))


def translated_bytes(path, image):
    # Use the same validation as APK preparation: confirm exact original
    # syscall bytes and regenerate TLS records from the declared source sites.
    import prepare_apk_native as native
    native.verify_library(path.parent, {"name": path.name, "sha256": syscalls.digest(image)})
    syscall_plan = read_plan(path, syscalls.MANIFEST_SUFFIX)
    sites = syscall_plan["syscalls"]
    result = bytearray(syscalls.rewrite_syscalls(image, gs.executable_segments(image) if sites else [], sites))
    records = bytes.fromhex(read_plan(path, tls.SUFFIX)["records"])
    for address, _, _, length, _, _, _, expected, replacement, _ in tls.RECORD.iter_unpack(records):
        start, end = file_range(image, address, length, True)
        if result[start:end] != expected[:length]:
            raise ValueError("overlapping or stale BoringCrypto translation site")
        result[start:end] = replacement[:length]
    return result


def check_original(image, layout=None):
    values, ranges, (start, end) = module_layout(image, layout)
    original = module_hmac(image, ranges)
    if not hmac.compare_digest(original, image[start:end]):
        raise ValueError("original BoringCrypto integrity hash does not match; refusing preparation")
    return values, ranges, (start, end), original


def prepare(path, layout=None):
    image = path.read_bytes()
    values, ranges, (start, end), original = check_original(image, layout)
    translated = translated_bytes(path, image)
    if translated[start:end] != original:
        raise ValueError("translation overlaps original BoringCrypto expected hash")
    expected = module_hmac(translated, ranges)
    # The loader must verify the source, prepared plans, original expected
    # bytes and final digest before applying this separate data patch. A
    # digest derived from arbitrary mapped bytes would mask corruption.
    return {"kind": KIND, "version": VERSION, "sha256": syscalls.digest(image),
            "algorithm": "hmac-sha256", "symbols": values,
            "original_expected": original.hex(), "translated_expected": expected.hex(),
            "gs_sha256": syscalls.digest(path.with_name(path.name + ".winand-gs.json").read_bytes()),
            "fs_sha256": syscalls.digest(path.with_name(path.name + fs.SUFFIX).read_bytes()),
            "syscalls_sha256": syscalls.digest(path.with_name(path.name + syscalls.MANIFEST_SUFFIX).read_bytes()),
            "tls_sha256": syscalls.digest(path.with_name(path.name + tls.SUFFIX).read_bytes())}


def prepare_translations(path, objdump, layout):
    # Check the original embedded integrity reference before publishing any
    # derived plans. Use a complete decoder pass, not the staged FS filter.
    import prepare_apk_native as native
    check_original(path.read_bytes(), layout)
    decoder = subprocess.check_output([objdump, "--version"], text=True).strip()
    native.prepare_library(path, objdump, decoder)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, nargs="+")
    layouts = parser.add_mutually_exclusive_group()
    layouts.add_argument("--layout", type=Path,
                         help="JSON source SHA-256 and exact linker symbol addresses for one stripped ELF")
    layouts.add_argument("--layout-dir", type=Path,
                         help="directory of optional layouts named <source SHA-256>.json")
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--verify", action="store_true")
    actions.add_argument("--prepare", action="store_true",
                         help="prepare complete syscall/FS/GS/TLS artifacts before the integrity reference")
    parser.add_argument("--objdump", default="llvm-objdump")
    args = parser.parse_args()
    try:
        if args.layout and len(args.elf) != 1:
            raise ValueError("--layout requires exactly one ELF; use --layout-dir for several")
        for path in args.elf:
            if not path.is_file() or fs.is_alias(path.lstat()):
                raise ValueError(f"expected a regular ELF file: {path}")
            layout_path = args.layout
            if args.layout_dir:
                candidate = args.layout_dir / (syscalls.digest(path.read_bytes()) + ".json")
                if candidate.is_file():
                    layout_path = candidate
            layout = json.loads(layout_path.read_text(encoding="utf-8")) if layout_path else None
            if args.prepare:
                prepare_translations(path, args.objdump, layout)
            plan = prepare(path, layout)
            destination = path.with_name(path.name + SUFFIX)
            if args.verify:
                if json.loads(destination.read_text(encoding="utf-8")) != plan:
                    raise ValueError("BoringCrypto integrity plan mismatch")
            else:
                fs.write_plan(destination, plan)
            print(destination)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, struct.error,
            subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
