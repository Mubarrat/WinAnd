import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from prepare_guest_tls import tls_template, compile_plans, RECORD, ELF_HEADER, PROGRAM_HEADER


class GuestTlsTemplateTests(unittest.TestCase):
    def test_fs_fixed_slot(self):
        replacement, thunk, fixups = tls_template(bytes.fromhex("64488b042528000000"), 0x1000, 0x2000, True)
        self.assertEqual(replacement.hex(), "e9fb0f000090909090")
        self.assertEqual(fixups, [12, 19])
        self.assertEqual(thunk[:-5].hex(), "65488b042558000000488b8000000000488b8028000000")
        self.assertEqual(0x2000 + len(thunk) + struct.unpack_from("<i", thunk, len(thunk)-4)[0], 0x1009)

    def test_gs_absolute_load(self):
        _, thunk, fixups = tls_template(bytes.fromhex("654c8b2425f8ffffff"), 0x1000, 0x2000, False)
        self.assertEqual(fixups, [13, 21])
        self.assertEqual(thunk[:-5].hex(), "654c8b2425580000004d8ba424000000004d8ba424000000004d8ba424f8ffffff")

    def test_gs_call_preserves_return_address(self):
        replacement, thunk, _ = tls_template(bytes.fromhex("65ff142510000000"), 0x1000, 0x2000, False)
        self.assertEqual(replacement[:4], bytes.fromhex("909090e8"))
        self.assertEqual(0x1008 + struct.unpack_from("<i", replacement, 4)[0], 0x2000)
        self.assertEqual(thunk[-3:], bytes.fromhex("41ffe3"))

    def test_reject_unsupported_and_stack_load(self):
        for code, fs in (("64488b242528000000", True), ("65488b242500000000", False), ("6590909090", False)):
            with self.subTest(code=code), self.assertRaises(ValueError):
                tls_template(bytes.fromhex(code), 0x1000, 0x2000, fs)

    def test_record_layout_and_original_bytes(self):
        encoding = bytes.fromhex("64488b042528000000")
        image = bytearray(0x200)
        ELF_HEADER.pack_into(image, 0, b"\x7fELF\x02\x01\x01".ljust(16, b"\0"), 3, 62, 1, 0, 64, 0, 0, 64, 56, 1, 64, 0, 0)
        PROGRAM_HEADER.pack_into(image, 64, 1, 5, 0, 0, 0, len(image), len(image), 4096)
        image[0x100:0x109] = encoding
        site = {"address": 0x100, "offset": 0x100, "bytes": encoding.hex()}
        records = compile_plans(image, [], [site])
        self.assertEqual(len(records), 115)
        self.assertEqual(RECORD.unpack(records)[:7], (0x100, 0x1000, 1, 9, 28, 12, 19))
        with self.assertRaises(ValueError):
            compile_plans(image, [], [site, site])
        with self.assertRaises(ValueError):
            compile_plans(image, [], [dict(site, offset=0x101)])


if __name__ == "__main__":
    unittest.main()
