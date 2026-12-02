"""Prepare x86-64 native libraries from explicit APKs into a new directory."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import tempfile
import zipfile

import plan_guest_fs as fs
import plan_guest_gs as gs
import prepare_guest_syscalls as syscalls
import prepare_guest_tls as tls

KIND = "apk-native-preparation"
VERSION = 1
ABI = "x86_64"
MANIFEST = "winand-native.json"
MIB = 1024 * 1024
MAX_PACKAGE = 2 * 1024 * MIB
MAX_TOTAL = 4 * 1024 * MIB
MAX_ENTRIES = 200000
MAX_LIBRARY = 256 * MIB
MAX_ENTRY = 512 * MIB
MAX_RATIO = 200
MAX_MANIFEST = 64 * MIB
SUFFIXES = (".winand-gs.json", fs.SUFFIX, syscalls.MANIFEST_SUFFIX, tls.SUFFIX)
OPTIONAL_SUFFIX = syscalls.IMAGE_SUFFIX
DYNAMIC = struct.Struct("<qQ")
LIBRARY = re.compile(r"[A-Za-z0-9_+.-]+\.so\Z", re.ASCII)
RESERVED = {"CON", "PRN", "AUX", "NUL", *(f"COM{i}" for i in range(1, 10)),
            *(f"LPT{i}" for i in range(1, 10))}


def digest_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(MIB), b""):
            digest.update(block)
    return digest.hexdigest()


def regular_file(path):
    info = path.lstat()
    if fs.is_alias(info) or not stat.S_ISREG(info.st_mode):
        raise ValueError(f"expected a regular file: {path}")
    return info


def directory(path):
    info = path.lstat()
    if fs.is_alias(info) or not stat.S_ISDIR(info.st_mode):
        raise ValueError(f"expected a real directory: {path}")


def snapshot_packages(paths, work):
    packages = []
    total = 0
    for index, path in enumerate(paths):
        if path.suffix.lower() != ".apk":
            raise ValueError(f"only explicit APK files are supported: {path}")
        if regular_file(path).st_size > MAX_PACKAGE:
            raise ValueError(f"APK exceeds input size limit: {path}")
        snapshot = work / f"{index}.apk"
        digest = hashlib.sha256()
        size = 0
        with path.open("rb") as source, snapshot.open("xb") as destination:
            for block in iter(lambda: source.read(MIB), b""):
                size += len(block)
                total += len(block)
                if size > MAX_PACKAGE or total > MAX_TOTAL:
                    raise ValueError("APK input size limit exceeded")
                digest.update(block)
                destination.write(block)
        packages.append(({"name": path.name, "size": size, "sha256": digest.hexdigest()},
                         snapshot))
    if not packages:
        raise ValueError("at least one APK is required")
    return packages


def validate_entry(info):
    name = info.orig_filename
    parts = name.removesuffix("/").split("/")
    if (name != info.filename or not name or "\\" in name or
            any(ord(char) < 32 or char == ":" for char in name) or
            any(part in ("", ".", "..") for part in parts)):
        raise ValueError(f"unsafe APK entry: {name!r}")
    mode = (info.external_attr >> 16) & 0xffff
    kind = stat.S_IFMT(mode)
    if kind not in (0, stat.S_IFDIR if info.is_dir() else stat.S_IFREG):
        raise ValueError(f"non-regular APK entry: {name}")
    if info.flag_bits & 1 or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
        raise ValueError(f"encrypted or unsupported APK entry: {name}")
    if (info.file_size > MAX_ENTRY or
            (info.file_size > 16 * MIB and info.file_size > MAX_RATIO * info.compress_size) or
            (info.compress_type == zipfile.ZIP_STORED and info.file_size != info.compress_size)):
        raise ValueError(f"APK entry exceeds expansion limits: {name}")
    if not info.is_dir() and Path(parts[-1]).suffix.lower() in (".apk", ".apks", ".apkm", ".xapk", ".aab"):
        raise ValueError(f"nested Android package is unsupported: {name}")
    return parts


def library_name(name):
    if (len(name) > 180 or not LIBRARY.fullmatch(name) or
            name.startswith(".") or name.split(".", 1)[0].upper() in RESERVED):
        raise ValueError(f"unsafe native library name: {name!r}")
    return name


def elf_metadata(image, name):
    if (len(image) < gs.ELF_HEADER.size or image[:7] != b"\x7fELF\x02\x01\x01" or
            image[16:20] != b"\x03\x00\x3e\x00"):
        raise ValueError(f"expected x86-64 ELF shared object: {name}")
    header = gs.ELF_HEADER.unpack_from(image)
    phoff, phsize, phnum = header[5], header[9], header[10]
    if (not phnum or phsize != gs.PROGRAM_HEADER.size or
            phoff + phsize * phnum > len(image)):
        raise ValueError(f"invalid ELF program headers: {name}")
    loads = []
    dynamic = []
    for index in range(phnum):
        kind, flags, offset, address, _, size, extent, _ = gs.PROGRAM_HEADER.unpack_from(
            image, phoff + index * phsize)
        if offset + size > len(image) or (kind == 1 and size > extent):
            raise ValueError(f"invalid ELF segment: {name}")
        if kind == 1:
            loads.append((address, address + size, offset))
        elif kind == 2:
            dynamic.append((offset, size))
    if not loads or len(dynamic) != 1:
        raise ValueError(f"expected one ELF dynamic segment: {name}")
    tls.image_end(image)
    offset, size = dynamic[0]
    if not size or size % DYNAMIC.size:
        raise ValueError(f"invalid ELF dynamic table: {name}")
    tags = {}
    for pos in range(offset, offset + size, DYNAMIC.size):
        tag, value = DYNAMIC.unpack_from(image, pos)
        if tag == 0:
            break
        if tag in (5, 10, 14):  # DT_STRTAB, DT_STRSZ, DT_SONAME
            if tag in tags:
                raise ValueError(f"duplicate ELF dynamic tag: {name}")
            tags[tag] = value
    else:
        raise ValueError(f"unterminated ELF dynamic table: {name}")
    if 14 not in tags:
        return name
    if 5 not in tags or 10 not in tags or tags[14] >= tags[10]:
        raise ValueError(f"invalid ELF SONAME: {name}")
    tables = [base + tags[5] - start for start, end, base in loads
              if start <= tags[5] and tags[5] + tags[10] <= end]
    if len(tables) != 1:
        raise ValueError(f"ambiguous ELF string table: {name}")
    start = tables[0] + tags[14]
    stop = image.find(b"\0", start, tables[0] + tags[10])
    if stop == -1:
        raise ValueError(f"unterminated ELF SONAME: {name}")
    return library_name(image[start:stop].decode("ascii"))


def extract_libraries(packages, destination):
    records = []
    identities = set()
    other_abi = False
    expanded = count = 0
    for index, (_, snapshot) in enumerate(packages):
        with zipfile.ZipFile(snapshot) as archive:
            entries = archive.infolist()
            count += len(entries)
            if count > MAX_ENTRIES:
                raise ValueError("APK entry count limit exceeded")
            seen = set()
            for info in entries:
                parts = validate_entry(info)
                if info.filename in seen:
                    raise ValueError(f"duplicate APK entry: {info.filename}")
                seen.add(info.filename)
                expanded += info.file_size
                if expanded > MAX_TOTAL:
                    raise ValueError("APK expansion budget exceeded")
                # zipfile checks local headers, central/local name agreement,
                # and overlapping member ranges when opening a member.
                with archive.open(info) as source:
                    if info.is_dir() or parts[0] != "lib" or not parts[-1].endswith(".so"):
                        continue
                    if len(parts) != 3:
                        raise ValueError(f"unsupported native library entry: {info.filename}")
                    if parts[1] != ABI:
                        other_abi = True
                        continue
                    name = library_name(parts[2])
                    if info.file_size > MAX_LIBRARY:
                        raise ValueError(f"native library exceeds size limit: {name}")
                    image = source.read(MAX_LIBRARY + 1)
                    if len(image) != info.file_size:
                        raise ValueError(f"truncated native library: {name}")
                    soname = elf_metadata(image, name)
                    # A filename or SONAME may not resolve to two different entries.
                    aliases = {name.casefold(), soname.casefold()}
                    if aliases & identities:
                        raise ValueError(f"duplicate native library identity: {name} ({soname})")
                    identities.update(aliases)
                    (destination / name).write_bytes(image)
                    records.append({"package": index, "entry": info.filename, "name": name,
                                    "soname": soname, "sha256": syscalls.digest(image)})
            if "AndroidManifest.xml" not in seen:
                raise ValueError(f"APK has no AndroidManifest.xml: {snapshot}")
    if not records and other_abi:
        raise ValueError(f"APK set has native libraries but none for {ABI}")
    return sorted(records, key=lambda record: record["name"])


def prepare_library(path, objdump, decoder):
    image = path.read_bytes()
    source = syscalls.digest(image)
    try:
        segments = gs.executable_segments(image)
    except ValueError as error:
        if str(error) != "ELF has no executable file-backed segments":
            raise
        segments = []
    gs_sites = syscall_sites = fs_sites = []
    used_decoder = decoder
    if segments:
        def decode(snapshot):
            output = subprocess.check_output([objdump, "-d", str(snapshot)], text=True)
            fixed, unsupported = fs.analyze(output, image, segments)
            if unsupported:
                raise ValueError(f"{path.name}: {unsupported} unsupported guest FS instructions")
            guest_gs, guest_syscalls = gs.analyze(objdump, snapshot, image, segments, source)
            return fixed, guest_gs, guest_syscalls

        with tempfile.TemporaryDirectory(dir=path.parent) as work:
            snapshot = Path(work) / "image.so"
            snapshot.write_bytes(image)
            try:
                fs_sites, gs_sites, syscall_sites = decode(snapshot)
            except subprocess.CalledProcessError:
                repaired = fs.normalize_symbol_indices(image, segments)
                if repaired is None:
                    raise
                snapshot.write_bytes(repaired[0])
                fs_sites, gs_sites, syscall_sites = decode(snapshot)
                used_decoder += fs.NORMALIZED
    translated = syscalls.rewrite_syscalls(image, segments, syscall_sites)
    records = tls.compile_plans(image, gs_sites, fs_sites)
    fs.write_plan(path.with_name(path.name + ".winand-gs.json"), {
        "version": gs.VERSION, "sha256": source, "decoder": used_decoder,
        "sites": gs_sites, "syscalls": syscall_sites})
    fs.write_plan(path.with_name(path.name + fs.SUFFIX), {
        "kind": fs.KIND, "version": fs.VERSION, "sha256": source,
        "decoder": used_decoder, "sites": fs_sites, "unsupported": 0})
    syscalls.publish(path, image, translated, syscall_sites, used_decoder)
    fs.write_plan(path.with_name(path.name + tls.SUFFIX), {
        "kind": "guest-tls-templates", "version": 1, "sha256": source,
        "template_sha256": syscalls.digest(records), "records": records.hex()})


def read_manifest(path):
    regular_file(path)
    if path.stat().st_size > MAX_MANIFEST:
        raise ValueError(f"manifest size limit exceeded: {path.name}")
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"invalid manifest: {path.name}")
    return data


def verify_library(library_dir, record):
    name = record["name"]
    source = record["sha256"]
    image = (library_dir / name).read_bytes()
    gs_plan, fs_plan, syscall_plan, templates = [
        read_manifest(library_dir / (name + suffix)) for suffix in SUFFIXES]
    if (any(plan.get("sha256") != source for plan in
            (gs_plan, fs_plan, syscall_plan, templates)) or
            gs_plan.get("version") != gs.VERSION or
            fs_plan.get("kind") != fs.KIND or fs_plan.get("version") != fs.VERSION or
            fs_plan.get("unsupported") != 0 or syscall_plan.get("kind") != syscalls.KIND or
            syscall_plan.get("version") != syscalls.VERSION or
            templates.get("kind") != "guest-tls-templates" or templates.get("version") != 1 or
            not isinstance(gs_plan.get("sites"), list) or not isinstance(fs_plan.get("sites"), list) or
            not isinstance(syscall_plan.get("syscalls"), list) or
            gs_plan.get("syscalls") != syscall_plan["syscalls"] or
            any(plan.get("decoder") != syscall_plan.get("decoder") for plan in (gs_plan, fs_plan))):
        raise ValueError(f"incompatible native preparation sidecars: {name}")
    sites = syscall_plan["syscalls"]
    segments = gs.executable_segments(image) if sites else []
    translated = syscalls.rewrite_syscalls(image, segments, sites)
    if syscall_plan.get("translated_sha256") != syscalls.digest(translated):
        raise ValueError(f"incorrect translated image digest: {name}")
    if sites:
        path = library_dir / (name + OPTIONAL_SUFFIX)
        if regular_file(path).st_size != len(image) or path.read_bytes() != translated:
            raise ValueError(f"unauthorized translated image bytes: {name}")
    records = tls.compile_plans(image, gs_plan["sites"], fs_plan["sites"])
    if (templates.get("template_sha256") != syscalls.digest(records) or
            templates.get("records") != records.hex()):
        raise ValueError(f"incorrect TLS template records: {name}")


def artifact_hashes(library_dir, record):
    name = record["name"]
    required = [name + suffix for suffix in SUFFIXES]
    optional = name + OPTIONAL_SUFFIX
    manifest = library_dir / (name + syscalls.MANIFEST_SUFFIX)
    plan = read_manifest(manifest)
    if (plan.get("kind") != syscalls.KIND or plan.get("version") != syscalls.VERSION or
            plan.get("sha256") != record["sha256"] or not isinstance(plan.get("syscalls"), list)):
        raise ValueError(f"invalid syscall manifest: {name}")
    if plan["syscalls"]:
        required.append(optional)
    elif os.path.lexists(library_dir / optional):
        raise ValueError(f"unexpected translated image: {name}")
    result = {}
    for filename in required:
        path = library_dir / filename
        regular_file(path)
        limit = MAX_LIBRARY if filename == optional else MAX_MANIFEST
        if path.stat().st_size > limit:
            raise ValueError(f"artifact size limit exceeded: {filename}")
        result[filename] = digest_file(path)
    translated_hash = result.get(optional, record["sha256"])
    if plan.get("translated_sha256") != translated_hash:
        raise ValueError(f"translated image hash mismatch: {name}")
    return result


def manifest_data(packages, records, decoder):
    return {"kind": KIND, "version": VERSION, "abi": ABI, "decoder": decoder,
            "formats": {"gs": gs.VERSION, "fs": fs.VERSION, "syscalls": syscalls.VERSION,
                        "tls": 1},
            "packages": [record for record, _ in packages], "libraries": records}


def verify_generation(packages, extracted, generation, records):
    directory(generation)
    manifest = generation / MANIFEST
    data = read_manifest(manifest)
    if not isinstance(data.get("decoder"), str):
        raise ValueError("invalid native generation manifest")
    libraries = generation / "lib"
    directory(libraries)
    expected_files = set()
    for record in records:
        name = record["name"]
        original = libraries / name
        regular_file(original)
        if (original.stat().st_size != (extracted / name).stat().st_size or
                digest_file(original) != record["sha256"]):
            raise ValueError(f"original native library hash mismatch: {name}")
        record["artifacts"] = artifact_hashes(libraries, record)
        verify_library(libraries, record)
        expected_files.update((name, *record["artifacts"]))
    if {path.name for path in libraries.iterdir()} != expected_files:
        raise ValueError("unexpected or missing files in native generation")
    if {path.name for path in generation.iterdir()} != {MANIFEST, "lib"}:
        raise ValueError("unexpected native generation contents")
    if data != manifest_data(packages, records, data["decoder"]):
        raise ValueError("native generation manifest or artifact hashes do not match")


def prepare(paths, output, objdump):
    output = output.absolute()
    if os.path.lexists(output):
        raise ValueError(f"output generation already exists: {output}")
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        work = Path(work)
        packages = snapshot_packages(paths, work)
        generation = work / "generation"
        libraries = generation / "lib"
        libraries.mkdir(parents=True)
        records = extract_libraries(packages, libraries)
        decoder = subprocess.check_output([objdump, "--version"], text=True).strip() if records else "unused"
        for record in records:
            prepare_library(libraries / record["name"], objdump, decoder)
            record["artifacts"] = artifact_hashes(libraries, record)
        fs.write_plan(generation / MANIFEST, manifest_data(packages, records, decoder))
        verify_generation(packages, libraries, generation, records)
        if os.path.lexists(output):
            raise ValueError(f"output generation already exists: {output}")
        generation.rename(output)
    return output


def verify(paths, generation):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        packages = snapshot_packages(paths, work)
        extracted = work / "lib"
        extracted.mkdir()
        records = extract_libraries(packages, extracted)
        verify_generation(packages, extracted, generation, records)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--objdump", default="llvm-objdump")
    parser.add_argument("--verify", action="store_true", help="verify an existing generation without disassembly")
    args = parser.parse_args()
    try:
        if args.verify:
            verify(args.paths, args.out_dir)
        else:
            prepare(args.paths, args.out_dir, args.objdump)
        print(args.out_dir)
    except (OSError, ValueError, RuntimeError, TypeError, AttributeError, KeyError,
            struct.error, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
