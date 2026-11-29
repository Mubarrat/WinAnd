"""Cache decoded x86-64 ELF guest GS sites without modifying the input image."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

VERSION = 4
STAGED_ART_SHA256 = "3b53de051a3004be76078506f7a6924e50b467fd4b3277b867afc13328d082d0"
ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
PROGRAM_HEADER = struct.Struct("<IIQQQQQQ")
INSTRUCTION = re.compile(
    r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2}[ \t]+)+)(\S.*)$"
)


def executable_segments(image):
    ident, kind, machine, _, _, phoff, _, _, _, phsize, phnum, *_ = (
        ELF_HEADER.unpack_from(image)
    )
    if ident[:7] != b"\x7fELF\x02\x01\x01" or kind != 3 or machine != 62:
        raise ValueError("expected a little-endian x86-64 ELF shared object")
    if phsize != PROGRAM_HEADER.size or phoff + phsize * phnum > len(image):
        raise ValueError("invalid ELF program header table")
    segments = []
    for index in range(phnum):
        kind, flags, offset, address, _, size, _, _ = PROGRAM_HEADER.unpack_from(
            image, phoff + index * phsize
        )
        if kind == 1 and flags & 1:
            if offset + size > len(image):
                raise ValueError("executable ELF segment exceeds the file")
            segments.append((address, address + size, offset))
    if not segments:
        raise ValueError("ELF has no executable file-backed segments")
    return segments


def decode_absolute_mov(encoding):
    """Decode GS-relative MOV with a 64-bit address and a signed disp32."""
    if len(encoding) != 9 or encoding[0] != 0x65:
        return None
    rex, opcode, modrm, sib = encoding[1:5]
    if rex not in (0x48, 0x4C) or opcode not in (0x89, 0x8B):
        return None
    if modrm & 0xC7 != 0x04 or sib != 0x25:
        return None
    return {
        "operation": "load" if opcode == 0x8B else "store",
        "register": ((modrm >> 3) & 7) | ((rex & 4) << 1),
        "displacement": int.from_bytes(encoding[5:], "little", signed=True),
    }


def emit_absolute_load(operand, tls_index, base_offset):
    """Emit an out-of-line load using the destination as the only scratch register."""
    register = operand["register"]
    if operand["operation"] != "load" or register == 4:
        raise ValueError("GS load thunk requires a non-stack destination register")
    if not 0 <= register <= 15 or not 0 <= tls_index <= 0xFFFFFFF:
        raise ValueError("invalid register or static TLS index")
    low = register & 7
    high = register >> 3
    # GS:[0x58] is the Windows x64 TEB's static TLS vector.
    vector = bytes((0x65, 0x48 | (high << 2), 0x8B, (low << 3) | 4, 0x25))
    vector += struct.pack("<i", 0x58)
    # mov reg,[reg+disp32]. R12 needs a SIB even when used alone.
    self_load = bytes((0x48 | (high << 2) | high, 0x8B, 0x80 | (low << 3) | low))
    if low == 4:
        self_load += b"\x24"
    return vector + b"".join(
        self_load + struct.pack("<i", displacement)
        for displacement in (tls_index * 8, base_offset, operand["displacement"])
    )


def relative_jump(address, destination):
    displacement = destination - (address + 5)
    if not -(1 << 31) <= displacement < (1 << 31):
        raise ValueError("GS thunk jump destination is outside rel32 range")
    return b"\xe9" + struct.pack("<i", displacement)


def build_absolute_load_patch(encoding, address, thunk_address, tls_index, base_offset):
    """Build an in-place jump and its thunk for a verified GS MOV load."""
    operand = decode_absolute_mov(encoding)
    if operand is None:
        raise ValueError("expected an absolute GS MOV instruction")
    thunk = emit_absolute_load(operand, tls_index, base_offset)
    continuation = address + len(encoding)
    replacement = relative_jump(address, thunk_address).ljust(len(encoding), b"\x90")
    return replacement, thunk + relative_jump(thunk_address + len(thunk), continuation)


def nterp_instruction(objdump, snapshot, address, encoding):
    # This staged ART build dispatches nterp handlers at 128-byte boundaries.
    # A linear sweep can interpret the previous handler's padding as code.
    handler = address & ~127
    output = subprocess.check_output(
        [objdump, "-d", f"--start-address={handler}",
         f"--stop-address={address + len(encoding)}", snapshot.resolve()],
        text=True,
    )
    for line in output.splitlines():
        match = INSTRUCTION.fullmatch(line)
        if not match or "%gs:" not in match[3]:
            continue
        corrected = int(match[1], 16)
        if corrected == address + 2 and bytes.fromhex(match[2]) == encoding[2:]:
            return corrected, encoding[2:], match[3]
    raise ValueError(f"cannot confirm nterp GS load boundary at {address:#x}")


def analyze(objdump, snapshot, image, segments, digest):
    output = subprocess.check_output([objdump, "-d", snapshot.resolve()], text=True)
    sites = {}
    syscalls = {}
    for line in output.splitlines():
        if "%gs:" not in line and not line.rstrip().endswith("syscall"):
            continue
        match = INSTRUCTION.fullmatch(line)
        if not match:
            if "%gs:" not in line:
                continue
            raise ValueError(f"cannot parse decoded GS instruction: {line}")
        address = int(match[1], 16)
        encoding = bytes.fromhex(match[2])
        instruction = match[3].strip()
        raw_syscall = instruction == "syscall"
        if not raw_syscall and "%gs:" not in instruction:
            continue
        if raw_syscall and encoding != b"\x0f\x05":
            raise ValueError(f"unsupported syscall encoding at {address:#x}")
        if digest == STAGED_ART_SHA256 and encoding.startswith(b"\x67\xf0\x65\x48\x8b"):
            address, encoding, instruction = nterp_instruction(objdump, snapshot, address, encoding)
        for start, end, offset in segments:
            if start <= address and address + len(encoding) <= end:
                offset += address - start
                if image[offset:offset + len(encoding)] != encoding:
                    raise ValueError(f"decoder bytes differ from ELF at {address:#x}")
                break
        else:
            raise ValueError(f"instruction outside executable ELF at {address:#x}")
        site = {"address": address, "offset": offset, "bytes": encoding.hex(),
                "instruction": instruction.strip()}
        operand = decode_absolute_mov(encoding)
        if operand is not None:
            site["absolute_mov64"] = operand
        records = syscalls if raw_syscall else sites
        if records.setdefault(address, site) != site:
            raise ValueError(f"conflicting decoded instructions at {address:#x}")
    return ([sites[address] for address in sorted(sites)],
            [syscalls[address] for address in sorted(syscalls)])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--objdump", default="llvm-objdump")
    args = parser.parse_args()

    try:
        image = args.elf.read_bytes()
        segments = executable_segments(image)
        digest = hashlib.sha256(image).hexdigest()
        decoder = subprocess.check_output([args.objdump, "--version"], text=True).strip()
        decoder_key = hashlib.sha256(decoder.encode()).hexdigest()
        args.cache.mkdir(parents=True, exist_ok=True)
        destination = args.cache / f"gs-v{VERSION}-{digest}-{decoder_key}.json"
        if destination.is_file():
            print(destination)
            return

        with tempfile.TemporaryDirectory(dir=args.cache) as directory:
            snapshot = Path(directory) / "image.so"
            snapshot.write_bytes(image)
            sites, syscalls = analyze(args.objdump, snapshot, image, segments, digest)
            plan = {"version": VERSION, "sha256": digest, "decoder": decoder,
                    "sites": sites, "syscalls": syscalls}
            temporary = Path(directory) / "plan.json"
            temporary.write_text(json.dumps(plan, indent=2) + "\n", encoding="utf-8")
            temporary.replace(destination)
        print(destination)
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
