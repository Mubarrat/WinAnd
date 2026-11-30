"""Write a DEX containing winand.probe.DexProbe.answer(), which returns 42."""

import argparse
import hashlib
from pathlib import Path
import struct
import zlib
from zipfile import ZipFile


def build_dex():
    strings = (b"I", b"Ljava/lang/Object;", b"Lwinand/probe/DexProbe;", b"answer")
    data = bytearray(0x70)

    def emit(fmt, *values):
        offset = len(data)
        data.extend(struct.pack("<" + fmt, *values))
        return offset

    string_ids = emit("4I", 0, 0, 0, 0)
    type_ids = emit("3I", 0, 1, 2)
    proto_ids = emit("3I", 0, 0, 0)
    method_ids = emit("HHI", 2, 0, 3)
    class_defs = emit("8I", 2, 1, 1, 0, 0xFFFFFFFF, 0, 0, 0)
    code = emit("4H2I3H", 1, 0, 0, 0, 0, 3, 0x0013, 42, 0x000F)
    class_data = len(data)
    # One public static direct method, with a two-byte ULEB128 code offset.
    emit("8B", 0, 0, 1, 0, 0, 9, (code & 127) | 128, code >> 7)
    struct.pack_into("<I", data, class_defs + 24, class_data)
    string_data = len(data)
    for index, value in enumerate(strings):
        struct.pack_into("<I", data, string_ids + 4 * index, len(data))
        data.extend(bytes([len(value)]) + value + b"\0")
    data.extend(b"\0" * (-len(data) % 4))
    mapping = len(data)
    items = (
        (0, 1, 0), (1, 4, string_ids), (2, 3, type_ids),
        (3, 1, proto_ids), (5, 1, method_ids), (6, 1, class_defs),
        (0x2001, 1, code), (0x2000, 1, class_data),
        (0x2002, 4, string_data), (0x1000, 1, mapping),
    )
    emit("I", len(items))
    for kind, count, offset in items:
        emit("HHII", kind, 0, count, offset)
    data[:8] = b"dex\n035\0"
    struct.pack_into(
        "<20I", data, 32, len(data), 0x70, 0x12345678, 0, 0, mapping,
        4, string_ids, 3, type_ids, 1, proto_ids, 0, 0, 1, method_ids,
        1, class_defs, len(data) - code, code,
    )
    data[12:32] = hashlib.sha1(data[32:]).digest()
    struct.pack_into("<I", data, 8, zlib.adler32(data[12:]))
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    dex = build_dex()
    if args.output.suffix.lower() == ".apk":
        with ZipFile(args.output, "w") as package:
            package.writestr("classes.dex", dex)
    else:
        args.output.write_bytes(dex)
