"""Compile existing guest FS/GS plans into relocatable TLS thunk templates."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile

from plan_guest_fs import collect_paths, supported, write_plan
from plan_guest_gs import ELF_HEADER, PROGRAM_HEADER, executable_segments, relative_jump

SUFFIX = ".winand-tls.json"
STRIDE = 64
PAGE = 4096
LIMIT = 256 * 1024 * 1024
RECORD = struct.Struct("<QQBBBBB15s15s64s")


def image_end(image):
    header = ELF_HEADER.unpack_from(image)
    phoff, phsize, phnum = header[5], header[9], header[10]
    if phsize != PROGRAM_HEADER.size or phoff + phsize * phnum > len(image):
        raise ValueError("invalid program headers")
    end = 0
    for _, flags, _, address, _, _, size, _ in sorted(
            (PROGRAM_HEADER.unpack_from(image, phoff + i * phsize)
             for i in range(phnum)
             if PROGRAM_HEADER.unpack_from(image, phoff + i * phsize)[0] == 1),
            key=lambda segment: segment[3]):
        if not size:
            continue
        if address + size > LIMIT or address // PAGE * PAGE < end or flags & 3 == 3:
            raise ValueError("unsupported ELF segment extent or permissions")
        end = (address + size + PAGE - 1) // PAGE * PAGE
    return end


def tls_template(encoding, address, target, fs):
    """Match the existing loader's supported instructions, with zero TLS fixups."""
    code = bytearray()
    fixups = []

    def emit(*values):
        code.extend(values)

    def disp(value):
        code.extend(struct.pack("<I", value))

    def vector(reg):
        emit(0x65, 0x48 | ((reg >> 3) << 2), 0x8b, ((reg & 7) << 3) | 4, 0x25)
        disp(0x58)

    def memory(scratch, operation, operand, displacement, wide=True, escaped=False, fix=False):
        low, high = scratch & 7, scratch >> 3
        emit((0x48 if wide else 0x40) | ((operand >> 3) << 2) | high)
        if escaped:
            emit(0x0f)
        emit(operation, 0x80 | ((operand & 7) << 3) | low)
        if low == 4:
            emit(0x24)
        if fix:
            fixups.append(len(code))
        disp(displacement)

    def load_base(scratch, slot=0):
        vector(scratch)
        memory(scratch, 0x8b, scratch, 0, fix=True)
        memory(scratch, 0x8b, scratch, slot, fix=True)

    call = False
    if fs:
        if not supported(encoding):
            raise ValueError("unsupported guest FS load")
        reg = ((encoding[3] >> 3) & 7) | ((encoding[1] & 4) << 1)
        load_base(reg, encoding[5])
    elif encoding == bytes.fromhex("65674c8b30"):
        emit(0x48, 0x8d, 0x64, 0x24, 0x80, 0x41, 0x53)
        load_base(14)
        emit(0x41, 0x89, 0xc3, 0x4f, 0x8b, 0x34, 0x1e,
             0x41, 0x5b, 0x48, 0x8d, 0xa4, 0x24, 0x80, 0, 0, 0)
    else:
        if len(encoding) < 8 or encoding[0] != 0x65:
            raise ValueError("unsupported guest GS encoding")
        prefix = encoding[1]
        narrow_compare, test, immediate, narrow_load = (prefix == x for x in (0x83, 0xf7, 0xc7, 0x8b))
        call = prefix == 0xff and encoding[2] == 0x14
        push = prefix == 0xff and encoding[2] == 0x34
        no_rex = narrow_compare or test or immediate or narrow_load or call or push
        zero_extend = prefix == 0x0f and encoding[2] == 0xb7
        word_store = prefix == 0x66 and encoding[2] == 0x89
        opcode = encoding[1 if no_rex else 2:]
        compare, compare_register = opcode[0] == 0x83, opcode[0] == 0x39
        store, load = opcode[0] == 0x89 or immediate, opcode[0] == 0x8b or zero_extend
        length = 12 if test or immediate else (10 if compare and not narrow_compare else
                 8 if narrow_load or call or push else 9)
        narrow_register = compare_register and prefix == 0x44
        if (len(encoding) != length or
                not (no_rex or zero_extend or word_store or narrow_register or prefix in (0x48, 0x4c)) or
                not (call or push or test or load or store or compare or compare_register) or
                ((test or immediate) and opcode[1] != 4) or opcode[1] & 0xc7 != 4 or
                opcode[2] != 0x25 or (compare and (opcode[1] != 0x3c or
                (not narrow_compare and prefix != 0x48)))):
            raise ValueError("unsupported guest GS encoding")
        reg = (opcode[1] >> 3) & 7
        extension = 0 if no_rex or zero_extend or word_store else (prefix >> 2) & 1
        stack = reg == 4 and not extension
        if load and stack:
            raise ValueError("guest GS load cannot use RSP as scratch")
        source = reg + 8 * extension
        scratch = source if load else (10 if source == 11 else 11)
        if not load and not call:
            emit(0x48, 0x8d, 0x64, 0x24, 0x80, 0x41, 0x50 + (scratch & 7))
            if stack:
                emit(0x41, 0x52, 0x4c, 0x8d, 0x94, 0x24, 0x90, 0, 0, 0)
        load_base(scratch)
        displacement = int.from_bytes(opcode[3:7], "little")
        operand = 10 if stack else source
        if call:
            memory(scratch, 0x8b, scratch, displacement)
            emit(0x41, 0xff, 0xe3)
        elif push:
            memory(scratch, 0x8b, scratch, displacement)
            emit(0x4c, 0x89, 0x9c, 0x24, 0x80, 0, 0, 0)
        elif test or immediate:
            memory(scratch, opcode[0], 0, displacement, False)
            code.extend(opcode[7:11])
        elif compare:
            memory(scratch, 0x83, 7, displacement, not narrow_compare)
            emit(opcode[7])
        elif compare_register:
            memory(scratch, 0x39, operand, displacement, not narrow_register)
        elif zero_extend:
            memory(scratch, 0xb7, source, displacement, False, True)
        elif word_store:
            emit(0x66)
            memory(scratch, 0x89, operand, displacement, False)
        else:
            memory(scratch, 0x89 if store else 0x8b, operand, displacement, not narrow_load)
        if not load and not call:
            if stack:
                emit(0x41, 0x5a)
            emit(0x41, 0x58 + (scratch & 7), 0x48, 0x8d, 0xa4, 0x24,
                 0x78 if push else 0x80, 0, 0, 0)
    if call:
        prefix = len(encoding) - 5
        replacement = b"\x90" * prefix + b"\xe8" + relative_jump(address + prefix, target)[1:]
    else:
        replacement = relative_jump(address, target).ljust(len(encoding), b"\x90")
        code.extend(relative_jump(target + len(code), address + len(encoding)))
    if len(code) > STRIDE or len(fixups) != 2:
        raise ValueError("TLS thunk exceeds reserved slot")
    return replacement, bytes(code), fixups


def compile_plans(image, gs, fs):
    end = image_end(image)
    segments = executable_segments(image) if gs or fs else []
    records = bytearray()
    occupied = []
    for is_fs, sites in ((False, gs), (True, fs)):
        previous_end = 0
        for site in sites:
            address, offset = site["address"], site["offset"]
            encoding = bytes.fromhex(site["bytes"])
            length = len(encoding)
            if (not 5 <= length <= 15 or address < previous_end or
                    not any(start <= address and address + length <= stop and
                            offset == base + address - start for start, stop, base in segments) or
                    image[offset:offset + length] != encoding):
                raise ValueError(f"invalid or overlapping guest TLS site at {address:#x}")
            target = end + len(records) // RECORD.size * STRIDE
            if target + STRIDE > LIMIT:
                raise ValueError("too many TLS thunks")
            try:
                replacement, thunk, fixups = tls_template(encoding, address, target, is_fs)
            except ValueError as error:
                raise ValueError(f"{error} at {address:#x}") from error
            records.extend(RECORD.pack(address, target, int(is_fs), length, len(thunk), *fixups,
                                       encoding, replacement, thunk))
            occupied.append((address, address + length))
            previous_end = address + length
    occupied.sort()
    if any(a[1] > b[0] for a, b in zip(occupied, occupied[1:])):
        raise ValueError("overlapping guest FS and GS sites")
    return bytes(records)


def prepare(path):
    image = path.read_bytes()
    source = hashlib.sha256(image).hexdigest()
    plans = []
    for suffix, versions in ((".winand-gs.json", (3, 4)), (".winand-fs.json", (1,))):
        sidecar = path.with_name(path.name + suffix)
        if not sidecar.is_file():
            plans.append([])
            continue
        plan = json.loads(sidecar.read_text(encoding="utf-8"))
        if (plan.get("sha256") != source or plan.get("version") not in versions or
                (suffix == ".winand-fs.json" and plan.get("kind") != "guest-fs-fixed-loads")):
            raise ValueError(f"stale or incompatible TLS plan: {sidecar}")
        plans.append(plan["sites"])
    if not any(plans):
        # Empty artifacts also invalidate a previously prepared nonempty plan.
        if not path.with_name(path.name + SUFFIX).exists():
            return
    data = compile_plans(image, *plans)
    write_plan(path.with_name(path.name + SUFFIX), {
        "kind": "guest-tls-templates", "version": 1, "sha256": source,
        "template_sha256": hashlib.sha256(data).hexdigest(), "records": data.hex()})


BINARY_SUFFIX = ".winand-tls.bin"
BINARY_INPUTS = (".winand-gs.json", ".winand-fs.json", SUFFIX, ".winand-syscalls.json")


def pack_verified_plan(path, stock=False):
    from prepare_apk_native import verify_library

    image = path.read_bytes()
    source = hashlib.sha256(image).digest()
    if stock:
        verify_library(path.parent, {"name": path.name, "sha256": source.hex()})
    inputs = []
    for suffix in BINARY_INPUTS:
        sidecar = path.with_name(path.name + suffix)
        inputs.append(sidecar.read_bytes() if sidecar.is_file() else None)
    gs_plan = json.loads(inputs[0]) if inputs[0] is not None else {}
    fs_plan = json.loads(inputs[1]) if inputs[1] is not None else {}
    templates = json.loads(inputs[2])
    if (templates.get("kind") != "guest-tls-templates" or templates.get("version") != 1 or
            any(plan.get("sha256") != source.hex() for plan in (gs_plan, fs_plan, templates) if plan) or
            (gs_plan and gs_plan.get("version") not in (3, 4)) or
            (fs_plan and (fs_plan.get("kind") != "guest-fs-fixed-loads" or fs_plan.get("version") != 1)) or
            (inputs[0] is not None and "sites" not in gs_plan) or
            (inputs[1] is not None and "sites" not in fs_plan)):
        raise ValueError("incompatible source plans for binary TLS")
    records = compile_plans(image, gs_plan.get("sites", []), fs_plan.get("sites", []))
    if templates.get("records") != records.hex() or templates.get("template_sha256") != hashlib.sha256(records).hexdigest():
        raise ValueError("prepared TLS records disagree with the source plans")
    sites = b"".join(struct.pack("<Q", site["address"]) for site in gs_plan.get("syscalls", []))
    payload = records + sites
    header = struct.pack("<8sII", b"WATLS001", len(records) // RECORD.size, len(sites) // 8)
    header += source + b"".join(hashlib.sha256(data).digest() if data is not None else bytes(32) for data in inputs)
    header += hashlib.sha256(payload).digest()
    with tempfile.TemporaryDirectory(dir=path.parent) as temporary:
        staged = Path(temporary) / "templates.bin"
        staged.write_bytes(header + payload)
        staged.replace(path.with_name(path.name + BINARY_SUFFIX))


def prepare_all(paths, objdump, stock=False, layout_dir=None):
    import subprocess
    from prepare_apk_native import prepare_library, verify_library
    from prepare_guest_fips import check_original, prepare as prepare_fips, SUFFIX as FIPS_SUFFIX

    libraries = []
    for path in collect_paths(paths):
        image = path.read_bytes()
        if stock and (len(image) < 64 or image[:7] != b"\x7fELF\x02\x01\x01"
                      or image[16:20] != b"\x03\x00\x3e\x00"):
            continue
        source = hashlib.sha256(image).hexdigest()
        layout = None
        fips = stock and path.name == "libcrypto.so"
        if fips:
            try:
                candidate = layout_dir / (source + ".json") if layout_dir else None
                if candidate and candidate.is_file():
                    layout = json.loads(candidate.read_text(encoding="utf-8"))
                check_original(image, layout)
            except (ValueError, OSError, struct.error, TypeError, AttributeError) as error:
                raise ValueError(f"{path} (SHA-256 {source}): {error}") from error
        libraries.append((path, source, fips, layout))
    if not libraries:
        raise ValueError("no libraries found for native preparation")

    try:
        decoder = subprocess.check_output([objdump, "--version"], text=True).strip()
    except subprocess.CalledProcessError as error:
        raise ValueError(f"cannot identify LLVM objdump: {error}") from error
    if not decoder:
        raise ValueError("LLVM objdump reported an empty version")
    for path, source, fips, layout in libraries:
        try:
            prepare_library(path, objdump, decoder)
            if hashlib.sha256(path.read_bytes()).hexdigest() != source:
                raise ValueError("original ELF changed during preparation")
            if fips:
                # prepare_fips verifies the native sidecars before projecting the digest.
                write_plan(path.with_name(path.name + FIPS_SUFFIX), prepare_fips(path, layout))
            elif not stock:
                verify_library(path.parent, {"name": path.name, "sha256": source})
            if stock:
                pack_verified_plan(path, stock=True)
        except (ValueError, OSError, struct.error, KeyError, subprocess.CalledProcessError) as error:
            raise ValueError(f"{path}: {error}") from error
    print(f"Prepared and verified {len(libraries)} x86-64 native libraries")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--prepare-all", action="store_true",
                        help="decode and prepare GS, FS and syscall artifacts as well as TLS templates")
    parser.add_argument("--objdump", default="llvm-objdump")
    parser.add_argument("--stock", action="store_true",
                        help="prepare a private stock AOSP staging tree including BoringCrypto")
    parser.add_argument("--fips-layout-dir", type=Path)
    parser.add_argument("--pack-existing", action="store_true", help="pack verified complete JSON plans")
    args = parser.parse_args()
    if args.fips_layout_dir and not args.stock:
        parser.error("--fips-layout-dir requires --stock")
    try:
        if args.prepare_all or args.stock:
            prepare_all(args.paths, args.objdump, args.stock, args.fips_layout_dir)
            return
        if args.pack_existing:
            packed = 0
            for path in collect_paths(args.paths):
                if not path.with_name(path.name + SUFFIX).is_file():
                    continue
                try:
                    pack_verified_plan(path)
                except (ValueError, OSError, struct.error, KeyError) as error:
                    print(f"{path}: {error}; retaining JSON loading")
                    continue
                packed += 1
            print(f"Packed {packed} verified native plans")
            if not packed:
                raise ValueError("no complete plans could be packed")
            return
        for path in collect_paths(args.paths):
            if any(path.with_name(path.name + suffix).is_file()
                   for suffix in (".winand-gs.json", ".winand-fs.json", SUFFIX)):
                try:
                    prepare(path)
                except (ValueError, OSError, struct.error, KeyError) as error:
                    raise ValueError(f"{path}: {error}") from error
    except (ValueError, OSError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
