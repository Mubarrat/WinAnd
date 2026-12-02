"""Prepare fixed-slot guest FS load plans for staged x86-64 ELF libraries."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import struct
import sys
import subprocess
import tempfile

from plan_guest_gs import INSTRUCTION, executable_segments

VERSION = 1
KIND = "guest-fs-fixed-loads"
SUFFIX = ".winand-fs.json"
NO_CANDIDATES = "no-fixed-load-candidates-v1"
NORMALIZED = " [symbol-section-index-repair-v2]"
SECTION_HEADER = struct.Struct("<IIQQQQIIQQ")
SYMBOL = struct.Struct("<IBBHQQ")


def normalize_symbol_indices(image, segments):
    """Repair invalid symbol references in a decoder snapshot, conservatively.

    Retain executable labels using a unique, file-backed executable section.
    Never alter the real ELF or any executable bytes. Other corruption fails.
    """
    shoff = struct.unpack_from("<Q", image, 40)[0]
    shsize, shnum, shstr = struct.unpack_from("<HHH", image, 58)
    if (not shnum or shnum >= 0xff00 or shsize != SECTION_HEADER.size or
            shstr >= shnum or shoff + shsize * shnum > len(image)):
        return None
    sections = [SECTION_HEADER.unpack_from(image, shoff + i * shsize)
                for i in range(shnum)]
    if sections[shstr][1] != 3:
        return None
    result = bytearray(image)
    changed = 0
    phoff = struct.unpack_from("<Q", image, 32)[0]
    phsize, phnum = struct.unpack_from("<HH", image, 54)
    for number, section in enumerate(sections):
        _, kind, flags, _, offset, size, link, _, _, entsize = section
        if kind not in (2, 11):  # SHT_SYMTAB / SHT_DYNSYM
            continue
        if (entsize != SYMBOL.size or size % entsize or offset + size > len(image) or
                link >= shnum or sections[link][1] != 3 or flags & 4):
            return None
        # A read-only PT_LOAD can include both metadata and executable code.
        # Check the actual file-backed sections, not the segment permissions.
        # Do not modify aliased section data, headers, or executable sections.
        stop = offset + size
        if (offset < 64 or
                (offset < phoff + phsize * phnum and phoff < stop) or
                (offset < shoff + shsize * shnum and shoff < stop)):
            return None
        for other_number, other in enumerate(sections):
            _, other_kind, _, _, other_offset, other_size, *_ = other
            if (other_number != number and other_kind not in (0, 8) and other_size and
                    offset < other_offset + other_size and other_offset < stop):
                return None
        string_offset, string_size = sections[link][4:6]
        if string_offset + string_size > len(image):
            return None
        strings = image[string_offset:string_offset + string_size]
        for pos in range(offset, stop, entsize):
            name_offset, info, _, index, value, extent = SYMBOL.unpack_from(image, pos)
            if index < shnum or index >= 0xff00:
                continue
            symbol_kind = info & 15
            if symbol_kind not in (0, 1, 2, 10):
                return None  # TLS and section-relative metadata need different rules.
            # Rust dylibs can retain a dynamic symbol for stripped compiler
            # metadata. Its zero value and original size are not a runtime
            # address range. Recognize only this precise non-code signature.
            name_end = strings.find(b"\0", name_offset)
            if name_end == -1:
                return None
            name = strings[name_offset:name_end]
            if (kind == 11 and info == 0x11 and value == 0 and extent > 0 and
                    name.startswith(b"rust_metadata_") and len(name) > len(b"rust_metadata_")):
                struct.pack_into("<H", result, pos + 6, 0xfff1)
                changed += 1
                continue
            # Determine whether the symbol touches an executable load segment.
            code = any(value < end and value + max(extent, 1) > start
                       for start, end, _ in segments)
            if code or symbol_kind in (2, 10):
                # Preserve code boundary information rather than deleting it.
                candidates = []
                for number, entry in enumerate(sections):
                    _, stype, sflags, address, file_offset, length, *_ = entry
                    if (stype != 1 or sflags & 6 != 6 or value < address or
                            value + max(extent, 1) > address + length):
                        continue
                    if any(start <= address and address + length <= end and
                           file_offset == segment_offset + address - start
                           for start, end, segment_offset in segments):
                        candidates.append(number)
                if len(candidates) != 1:
                    return None
                replacement = candidates[0]
            else:
                # Non-code metadata cannot establish an executable boundary.
                # SHN_ABS retains the symbol value in the decoder-only view.
                replacement = 0xfff1
            struct.pack_into("<H", result, pos + 6, replacement)
            changed += 1
    if not changed:
        return None
    for section in sections:
        _, kind, flags, _, offset, size, *_ = section
        if flags & 4 and (kind == 8 or offset + size > len(image) or
                          result[offset:offset + size] != image[offset:offset + size]):
            return None
    return bytes(result), changed


def supported(encoding):
    return (len(encoding) == 9 and encoding[0] == 0x64 and
            encoding[1] in (0x48, 0x4c) and encoding[2] == 0x8b and
            encoding[3] & 0xc7 == 4 and encoding[4] == 0x25 and
            not any(encoding[6:]) and encoding[5] <= 80 and encoding[5] % 8 == 0 and
            (((encoding[3] >> 3) & 7) | ((encoding[1] & 4) << 1)) != 4)


def has_fixed_load_candidate(image, segments):
    # A byte search is only a negative filter. Never turn raw matches into
    # patch sites: they can occur inside other instructions or embedded data.
    for start, end, offset in segments:
        stop = offset + end - start
        for prefix in (b"\x64\x48\x8b", b"\x64\x4c\x8b"):
            position = image.find(prefix, offset, stop)
            while position != -1:
                if position + 9 <= stop and supported(image[position:position + 9]):
                    return True
                position = image.find(prefix, position + 1, stop)
    return False


def analyze(output, image, segments):
    sites = {}
    unsupported = 0
    for line in output.splitlines():
        if "%fs:" not in line:
            continue
        match = INSTRUCTION.fullmatch(line)
        if not match:
            raise ValueError(f"cannot parse decoded FS instruction: {line}")
        address = int(match[1], 16)
        encoding = bytes.fromhex(match[2])
        if not supported(encoding):
            unsupported += 1
            continue
        for start, end, offset in segments:
            if start <= address and address + len(encoding) <= end:
                offset += address - start
                if image[offset:offset + len(encoding)] != encoding:
                    raise ValueError(f"decoder bytes differ from ELF at {address:#x}")
                break
        else:
            raise ValueError(f"FS instruction outside executable ELF at {address:#x}")
        site = {"address": address, "offset": offset, "bytes": encoding.hex()}
        if sites.setdefault(address, site) != site:
            raise ValueError(f"conflicting FS instructions at {address:#x}")
    result = [sites[address] for address in sorted(sites)]
    if any(a["address"] + 9 > b["address"] for a, b in zip(result, result[1:])):
        raise ValueError("overlapping FS instructions")
    return result, unsupported


def read_cached(path, digest, decoder):
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        if (data.get("kind") == KIND and data.get("version") == VERSION and
                data.get("sha256") == digest and data.get("decoder") == decoder and
                isinstance(data.get("sites"), list) and isinstance(data.get("unsupported"), int)):
            return data
    except (OSError, ValueError, AttributeError):
        pass
    return None


def write_plan(path, plan):
    # Publish only complete plans. Do not modify the original ELF.
    with tempfile.TemporaryDirectory(dir=path.parent) as directory:
        temporary = Path(directory) / "plan.json"
        temporary.write_text(json.dumps(plan, indent=2) + "\n", encoding="utf-8")
        temporary.replace(path)


def prepare(paths, objdump, fallback_objdump=None, allow_incomplete=False):
    decoders = []
    for tool in dict.fromkeys(filter(None, (objdump, fallback_objdump))):
        version = subprocess.check_output([tool, "--version"], text=True).strip()
        decoders.append((tool, version))
    known = {}
    failed = []
    files = loads = unsupported = generated = no_candidates = 0
    print(f"Guest FS: checking {len(paths)} candidate files", flush=True)
    for number, path in enumerate(paths, 1):
        if number % 25 == 0:
            print(f"Guest FS: checked {number - 1}/{len(paths)} candidates", flush=True)
        image = path.read_bytes()
        # A staging tree can include 32-bit libraries and linker scripts.
        if len(image) < 64 or image[:7] != b"\x7fELF\x02\x01\x01" or image[16:20] != b"\x03\x00\x3e\x00":
            continue
        digest = hashlib.sha256(image).hexdigest()
        destination = path.with_name(path.name + SUFFIX)
        plan = next((cached for _, version in decoders
                     if (cached := read_cached(destination, digest, version)) is not None), None)
        if plan is None:
            plan = next((cached for _, version in decoders
                         if (cached := read_cached(destination, digest, version + NORMALIZED)) is not None), None)
        if plan is None:
            plan = read_cached(destination, digest, NO_CANDIDATES)
            if plan is not None and (plan["sites"] or plan["unsupported"] != 0):
                plan = None
        if plan is None:
            plan = known.get(digest)
            if plan is None:
                try:
                    segments = executable_segments(image)
                except ValueError as error:
                    if str(error) != "ELF has no executable file-backed segments":
                        raise
                    segments = []
                # Data-only ELF libraries need no disassembly or translation.
                sites, remaining = [], 0
                decoder = decoders[0][1]
                if segments and not has_fixed_load_candidate(image, segments):
                    # No supported instruction can exist in this image. Other
                    # FS forms are not counted because no decoder was run.
                    decoder = NO_CANDIDATES
                elif segments:
                    print(f"Guest FS: decoding {number}/{len(paths)} {path}", flush=True)
                    # Decode a snapshot of the exact bytes being hashed.
                    with tempfile.TemporaryDirectory() as directory:
                        snapshot = Path(directory) / "image.so"
                        snapshot.write_bytes(image)
                        for tool, version in decoders:
                            try:
                                output = subprocess.check_output([tool, "-d", str(snapshot)],
                                                                 text=True, stderr=subprocess.PIPE)
                            except subprocess.CalledProcessError as error:
                                detail = (error.stderr or "no decoder diagnostic").strip()
                                print(f"Guest FS: decoder failed for {path} ({tool}, exit {error.returncode}): "
                                      f"{detail}", file=sys.stderr, flush=True)
                                if "invalid section index" not in detail:
                                    continue
                                repaired = normalize_symbol_indices(image, segments)
                                if repaired is None:
                                    continue
                                normalized, count = repaired
                                repaired_path = snapshot.with_name("decoder-view.so")
                                repaired_path.write_bytes(normalized)
                                try:
                                    output = subprocess.check_output([tool, "-d", str(repaired_path)],
                                                                     text=True, stderr=subprocess.PIPE)
                                except subprocess.CalledProcessError as retry:
                                    print(f"Guest FS: metadata retry failed for {path}: "
                                          f"{(retry.stderr or 'no decoder diagnostic').strip()}",
                                          file=sys.stderr, flush=True)
                                    continue
                                print(f"Guest FS: normalized {count} symbol section references for {path}",
                                      flush=True)
                                version += NORMALIZED
                            sites, remaining = analyze(output, image, segments)
                            decoder = version
                            break
                        else:
                            failed.append(path)
                            # A stale or incompatible sidecar can make the runtime reject
                            # this ELF. Never silently delete it or publish an empty plan.
                            if destination.exists():
                                raise ValueError(f"decoder failed with existing FS plan: {destination}; "
                                                 "inspect the plan before retrying")
                            continue
                plan = {"kind": KIND, "version": VERSION, "sha256": digest,
                        "decoder": decoder, "sites": sites, "unsupported": remaining}
            write_plan(destination, plan)
            generated += 1
        known[digest] = plan
        files += 1
        loads += len(plan["sites"])
        unsupported += plan["unsupported"]
        no_candidates += plan["decoder"] == NO_CANDIDATES
    if not files and not failed:
        raise ValueError("no x86-64 ELF shared objects found")
    print(f"Guest FS: {files} libraries, {generated} plans updated, {loads} fixed loads, "
          f"{unsupported} other FS instructions observed and left unchanged, "
          f"{no_candidates} libraries without fixed-load candidates (other forms not counted), "
          f"{len(failed)} libraries with failed decoding", flush=True)
    if failed:
        for path in failed:
            print(f"Guest FS: no plan generated for {path}; existing FS recovery remains available",
                  file=sys.stderr, flush=True)
        if not allow_incomplete or not files:
            raise ValueError("incomplete guest FS coverage; retry with a compatible LLVM objdump "
                             "or explicitly set WINAND_FS_ALLOW_INCOMPLETE=1")


def is_alias(info):
    # Windows name-surrogate reparse points include junctions and WSL links.
    # Some are reported as regular files by is_file(), but cannot be opened
    # by native Windows processes. Never follow extracted Android links.
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_reparse_tag", 0) & 0x20000000)


def collect_paths(roots):
    paths = set()
    skipped = 0

    def walk_error(error):
        raise error

    for root in roots:
        root = root.absolute()
        info = root.lstat()
        if is_alias(info):
            raise ValueError(f"explicit input is a link; supply its real path: {root}")
        if stat.S_ISREG(info.st_mode):
            paths.add(root)
            continue
        if not stat.S_ISDIR(info.st_mode):
            raise ValueError(f"expected an ELF or staging directory: {root}")
        for directory, dirs, files in os.walk(root, followlinks=False, onerror=walk_error):
            directory = Path(directory)
            for name in dirs[:]:
                path = directory / name
                info = path.lstat()
                if is_alias(info):
                    dirs.remove(name)
                    skipped += 1
            for name in files:
                if not name.lower().endswith(".so"):
                    continue
                path = directory / name
                info = path.lstat()
                if is_alias(info):
                    skipped += 1
                    continue
                if stat.S_ISREG(info.st_mode):
                    paths.add(path)
    print(f"Guest FS: skipped {skipped} staged filesystem aliases", flush=True)
    return sorted(paths)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--objdump", default="llvm-objdump")
    parser.add_argument("--fallback-objdump", default=os.environ.get("WINAND_FS_FALLBACK_OBJDUMP"),
                        help="alternative LLVM objdump to try when the primary decoder fails")
    parser.add_argument("--allow-incomplete", action="store_true",
                        default=os.environ.get("WINAND_FS_ALLOW_INCOMPLETE") == "1",
                        help="allow explicitly reported decoder failures (no plan is generated)")
    args = parser.parse_args()
    try:
        prepare(collect_paths(args.paths), args.objdump, args.fallback_objdump, args.allow_incomplete)
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
