import hashlib
import json
from pathlib import Path
import stat
import shutil
import subprocess
import io
from contextlib import redirect_stderr
import struct
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import plan_guest_fs as planner


class GuestFsPlanTests(unittest.TestCase):
    def test_fixed_loads(self):
        for reg in range(16):
            for offset in range(0, 88, 8):
                encoding = bytes((0x64, 0x48 | ((reg >> 3) << 2), 0x8b,
                                  ((reg & 7) << 3) | 4, 0x25, offset, 0, 0, 0))
                self.assertEqual(planner.supported(encoding), reg != 4)
        for encoding in ("65488b042528000000", "644889042528000000",
                         "64488b042558000000", "64488b042528000001",
                         "64488b042529000000", "64488b00"):
            self.assertFalse(planner.supported(bytes.fromhex(encoding)))

    def test_negative_filter_only_checks_complete_executable_candidates(self):
        load = bytes.fromhex("644c8b242528000000")
        image = b"\x90" + load + b"\x90"
        self.assertTrue(planner.has_fixed_load_candidate(image, [(0x1000, 0x1009, 1)]))
        self.assertFalse(planner.has_fixed_load_candidate(image, [(0x1000, 0x1008, 1)]))
        self.assertFalse(planner.has_fixed_load_candidate(image, [(0x1000, 0x1001, 0)]))
        self.assertFalse(planner.has_fixed_load_candidate(
            bytes.fromhex("644889042528000000"), [(0x1000, 0x1009, 0)]))

    def test_no_fixed_load_candidates_do_not_require_decoder(self):
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, 0, 64,
                             0, 0, 64, 56, 1, 0, 0, 0)
        segment = struct.pack("<IIQQQQQQ", 1, 5, 120, 0x1000, 0, 9, 9, 1)
        image = header + segment + bytes.fromhex("644889042528000000")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "librust.dylib.so"
            path.write_bytes(image)
            for _ in range(2):
                with patch("subprocess.check_output", side_effect=["llvm test"]) as decoder:
                    planner.prepare([path], "llvm-objdump")
                    self.assertEqual(decoder.call_count, 1)
                plan = json.loads(Path(str(path) + planner.SUFFIX).read_text())
                self.assertEqual(plan["decoder"], planner.NO_CANDIDATES)
                self.assertEqual(plan["sites"], [])
                self.assertEqual(plan["sha256"], hashlib.sha256(image).hexdigest())

    def test_repair_invalid_symbol_section_indices(self):
        # One executable section, one string table, one dynamic symbol table.
        # Both a function and an object have stale section indices.
        load = bytes.fromhex("64488b042528000000")
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        shoff, shnum = 256, 4
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, 0, 64,
                             shoff, 0, 64, 56, 1, 64, shnum, 2)
        segment = struct.pack("<IIQQQQQQ", 1, 5, 120, 0x1000, 0, 9, 9, 1)
        image = bytearray(shoff + shnum * 64)
        image[:129] = header + segment + load
        image[136:140] = b"\0fn\0"
        struct.pack_into("<IBBHQQ", image, 184, 1, 0x12, 0, 31, 0x1000, 9)
        struct.pack_into("<IBBHQQ", image, 208, 1, 0x11, 0, 32, 0x3000, 8)
        for i, fields in enumerate((
                (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
                (0, 1, 6, 0x1000, 120, 9, 0, 0, 1, 0),
                (0, 3, 0, 0, 136, 4, 0, 0, 1, 0),
                (0, 11, 2, 0, 160, 72, 2, 1, 8, 24))):
            struct.pack_into("<IIQQQQIIQQ", image, shoff + i * 64, *fields)
        original = bytes(image)
        segments = [(0x1000, 0x1009, 120)]
        repaired, count = planner.normalize_symbol_indices(original, segments)
        self.assertEqual(count, 2)
        self.assertEqual(struct.unpack_from("<H", repaired, 190)[0], 1)
        self.assertEqual(struct.unpack_from("<H", repaired, 214)[0], 0xfff1)
        self.assertEqual(repaired[120:129], load)
        self.assertIsNone(planner.normalize_symbol_indices(repaired, segments))
        # A code symbol cannot be converted into a non-code label.
        struct.pack_into("<Q", image, 192, 0x9000)
        self.assertIsNone(planner.normalize_symbol_indices(bytes(image), segments))
        # Retry and reuse the repaired decoder cache; hash the original bytes.
        output = " 1000: 64 48 8b 04 25 28 00 00 00\tmovq %fs:0x28, %rax\n"
        failure = subprocess.CalledProcessError(1, ["llvm"], stderr="invalid section index: 31")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "rust.dylib.so"
            path.write_bytes(original)
            with (redirect_stderr(io.StringIO()),
                  patch("subprocess.check_output", side_effect=["llvm test", failure, output])):
                planner.prepare([path], "llvm")
            plan = json.loads(Path(str(path) + planner.SUFFIX).read_text())
            self.assertEqual(plan["decoder"], "llvm test" + planner.NORMALIZED)
            self.assertEqual(plan["sha256"], hashlib.sha256(original).hexdigest())
            self.assertEqual(len(plan["sites"]), 1)
            self.assertEqual(path.read_bytes(), original)
            with patch("subprocess.check_output", return_value="llvm test") as decoder:
                planner.prepare([path], "llvm")
                self.assertEqual(decoder.call_count, 1)

    @staticmethod
    def rust_metadata_fixture():
        # Match the relevant bytemuck diagnostic: a zero-valued metadata
        # OBJECT of size 606940, with index 31 in a 25-section ELF. The
        # executable PT_LOAD contains both .dynsym and .text.
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        shoff, shnum = 0x4500, 25
        image = bytearray(shoff + shnum * 64)
        struct.pack_into("<16sHHIQQQIHHHHHH", image, 0, ident, 3, 62, 1,
                         0, 64, shoff, 0, 64, 56, 1, 64, shnum, 23)
        struct.pack_into("<IIQQQQQQ", image, 64, 1, 5, 0, 0, 0,
                         0xc70, 0xc70, 0x4000)
        strings = b"\0function\0rust_metadata_bytemuck_878ccb72ea09414\0"
        names = b"\0.dynsym\0.dynstr\0.text\0.shstrtab\0"
        image[0x44c:0x44c + len(strings)] = strings
        image[0x4240:0x4240 + len(names)] = names
        load = bytes.fromhex("64488b042528000000c3")
        image[0x9f0:0x9f0 + len(load)] = load
        struct.pack_into("<IBBHQQ", image, 0x250, 1, 0x12, 0, 15, 0x9f0, len(load))
        struct.pack_into("<IBBHQQ", image, 0x268, 10, 0x11, 0, 31, 0, 606940)
        for index, name, fields in (
                (3, b".dynsym", (11, 2, 0x238, 0x238, 72, 8, 1, 8, 24)),
                (8, b".dynstr", (3, 2, 0x44c, 0x44c, len(strings), 0, 0, 1, 0)),
                (15, b".text", (1, 6, 0x9f0, 0x9f0, len(load), 0, 0, 16, 0)),
                (23, b".shstrtab", (3, 0, 0, 0x4240, len(names), 0, 0, 1, 0))):
            struct.pack_into("<IIQQQQIIQQ", image, shoff + index * 64,
                             names.index(name), *fields)
        return bytes(image)

    def test_stripped_rust_metadata_in_executable_segment(self):
        image = self.rust_metadata_fixture()
        segments = planner.executable_segments(image)
        repaired, count = planner.normalize_symbol_indices(image, segments)
        self.assertEqual(count, 1)
        self.assertEqual(struct.unpack_from("<H", repaired, 0x26e)[0], 0xfff1)
        self.assertEqual(repaired[:0x26e], image[:0x26e])
        self.assertEqual(repaired[0x270:], image[0x270:])
        # Do not classify arbitrary zero-valued objects as stripped metadata.
        unknown = bytearray(image)
        unknown[0x44c + 10] = ord("x")
        self.assertIsNone(planner.normalize_symbol_indices(bytes(unknown), segments))
        # Reject any overlapping executable section, even if the symbol
        # table is not itself marked executable.
        overlap = bytearray(image)
        struct.pack_into("<Q", overlap, 0x4500 + 15 * 64 + 24, 0x268)
        self.assertIsNone(planner.normalize_symbol_indices(bytes(overlap), segments))

    @unittest.skipUnless(shutil.which("llvm-objdump"), "LLVM objdump unavailable")
    def test_real_decoder_stripped_rust_metadata(self):
        image = self.rust_metadata_fixture()
        tool = shutil.which("llvm-objdump")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "libbytemuck.dylib.so"
            path.write_bytes(image)
            result = subprocess.run([tool, "-d", str(path)], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("invalid section index: 31", result.stderr)
            planner.prepare([path], tool)
            plan = json.loads(Path(str(path) + planner.SUFFIX).read_text())
            self.assertEqual(plan["sha256"], hashlib.sha256(image).hexdigest())
            self.assertEqual(plan["sites"], [{"address": 0x9f0, "offset": 0x9f0,
                                             "bytes": "64488b042528000000"}])
            self.assertEqual(path.read_bytes(), image)
            with patch("subprocess.check_output", wraps=subprocess.check_output) as decoder:
                planner.prepare([path], tool)
                self.assertEqual(decoder.call_count, 1)

    def test_scan_only_decoded_verified_loads(self):
        load = bytes.fromhex("64488b042528000000")
        store = bytes.fromhex("644889042528000000")
        output = (" 1000: 64 48 8b 04 25 28 00 00 00\tmovq %fs:0x28, %rax\n"
                  " 1009: 64 48 89 04 25 28 00 00 00\tmovq %rax, %fs:0x28\n")
        image = load + store
        records, remaining = planner.analyze(output, image, [(0x1000, 0x1012, 0)])
        self.assertEqual(records, [{"address": 0x1000, "offset": 0, "bytes": load.hex()}])
        self.assertEqual(remaining, 1)
        with self.assertRaisesRegex(ValueError, "decoder bytes differ"):
            planner.analyze(output, store + store, [(0x1000, 0x1012, 0)])
        with self.assertRaisesRegex(ValueError, "outside executable"):
            planner.analyze(output, image, [(0x1009, 0x1012, 9)])

    def test_windows_name_surrogate_is_not_a_regular_library(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            alias = root / "libc.so"
            alias.touch()
            actual = root / "libart.so"
            actual.touch()
            # WSL symlink (0xA000001D): a name-surrogate reparse point
            # that need not have the POSIX symlink mode bit on Windows.
            real_lstat = Path.lstat
            def lstat(path, *args, **kwargs):
                if path == alias:
                    return SimpleNamespace(st_mode=stat.S_IFREG, st_reparse_tag=0xA000001D)
                return real_lstat(path, *args, **kwargs)
            with patch.object(Path, "lstat", lstat):
                self.assertEqual(planner.collect_paths([root]), [actual])
            self.assertFalse(planner.is_alias(SimpleNamespace(
                st_mode=stat.S_IFREG, st_reparse_tag=0x9000001A)))

    def test_scan_skips_file_and_directory_aliases(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "system"
            root.mkdir()
            outside = root.parent / "outside"
            outside.mkdir()
            (outside / "outside.so").touch()
            actual = root / "libart.so"
            actual.touch()
            try:
                (root / "libc.so").symlink_to("/apex/com.android.runtime/lib64/bionic/libc.so")
                (root / "libalias.so").symlink_to(actual)
                (root / "alias-dir").symlink_to(outside, target_is_directory=True)
            except (OSError, NotImplementedError) as error:
                self.skipTest(f"symbolic links unavailable: {error}")
            self.assertEqual(planner.collect_paths([root]), [actual])
            with self.assertRaisesRegex(ValueError, "explicit input is a link"):
                planner.collect_paths([root / "libalias.so"])

    def test_regular_file_read_failure_is_not_hidden(self):
        with tempfile.TemporaryDirectory() as temp:
            actual = Path(temp) / "libart.so"
            actual.touch()
            paths = planner.collect_paths([Path(temp)])
            with (patch("subprocess.check_output", return_value="llvm test"),
                  patch.object(Path, "read_bytes", side_effect=PermissionError("denied"))):
                with self.assertRaisesRegex(PermissionError, "denied"):
                    planner.prepare(paths, "llvm-objdump")

    def test_decoder_failure_continues_and_reports_original_path(self):
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, 0, 64,
                             0, 0, 64, 56, 1, 0, 0, 0)
        segment = struct.pack("<IIQQQQQQ", 1, 5, 120, 0x1000, 0, 9, 9, 1)
        load = bytes.fromhex("64488b042528000000")
        output = " 1000: 64 48 8b 04 25 28 00 00 00\tmovq %fs:0x28, %rax\n"
        failure = subprocess.CalledProcessError(1, ["llvm-objdump"], stderr="invalid section index: 27")
        with tempfile.TemporaryDirectory() as temp:
            a, b = Path(temp) / "bad.so", Path(temp) / "good.so"
            a.write_bytes(header + segment + load + b"\x90")
            b.write_bytes(header + segment + load)
            errors = io.StringIO()
            with (redirect_stderr(errors),
                  patch("subprocess.check_output", side_effect=["llvm test", failure, output])):
                with self.assertRaisesRegex(ValueError, "incomplete guest FS coverage"):
                    planner.prepare([a, b], "llvm-objdump")
            self.assertIn(str(a), errors.getvalue())
            self.assertIn("invalid section index: 27", errors.getvalue())
            self.assertFalse(Path(str(a) + planner.SUFFIX).exists())
            self.assertTrue(Path(str(b) + planner.SUFFIX).exists())
            with (redirect_stderr(errors),
                  patch("subprocess.check_output", side_effect=["llvm test", failure])):
                planner.prepare([a, b], "llvm-objdump", allow_incomplete=True)
            self.assertFalse(Path(str(a) + planner.SUFFIX).exists())
            Path(str(a) + planner.SUFFIX).write_text("stale")
            with (redirect_stderr(errors),
                  patch("subprocess.check_output", side_effect=["llvm test", failure])):
                with self.assertRaisesRegex(ValueError, "existing FS plan"):
                    planner.prepare([a, b], "llvm-objdump", allow_incomplete=True)

    def test_alternative_decoder_is_used_and_cached(self):
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, 0, 64,
                             0, 0, 64, 56, 1, 0, 0, 0)
        segment = struct.pack("<IIQQQQQQ", 1, 5, 120, 0x1000, 0, 9, 9, 1)
        load = bytes.fromhex("64488b042528000000")
        output = " 1000: 64 48 8b 04 25 28 00 00 00\tmovq %fs:0x28, %rax\n"
        failure = subprocess.CalledProcessError(1, ["primary"], stderr="invalid section index: 27")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "libart.so"
            path.write_bytes(header + segment + load)
            with (redirect_stderr(io.StringIO()),
                  patch("subprocess.check_output", side_effect=["LLVM A", "LLVM B", failure, output])):
                planner.prepare([path], "primary", "fallback")
            plan = json.loads(Path(str(path) + planner.SUFFIX).read_text())
            self.assertEqual(plan["decoder"], "LLVM B")
            self.assertEqual(len(plan["sites"]), 1)
            with patch("subprocess.check_output", side_effect=["LLVM A", "LLVM B"]) as decoder:
                planner.prepare([path], "primary", "fallback")
                self.assertEqual(decoder.call_count, 2)

    def test_prepare_snapshot_cache_and_duplicate_libraries(self):
        # A minimal ELF program-header table sufficient for executable_segments.
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, 0, 64,
                             0, 0, 64, 56, 1, 0, 0, 0)
        load = bytes.fromhex("64488b042528000000")
        segment = struct.pack("<IIQQQQQQ", 1, 5, 120, 0x1000, 0, 9, 9, 1)
        image = header + segment + load
        output = " 1000: 64 48 8b 04 25 28 00 00 00\tmovq %fs:0x28, %rax\n"
        with tempfile.TemporaryDirectory() as temp:
            a, b = Path(temp) / "a.so", Path(temp) / "b.so"
            a.write_bytes(image)
            b.write_bytes(image)
            with patch("subprocess.check_output", side_effect=["llvm test", output]) as decoder:
                planner.prepare([a, b], "llvm-objdump")
                self.assertEqual(decoder.call_count, 2)
            for path in (a, b):
                plan = json.loads(Path(str(path) + planner.SUFFIX).read_text())
                self.assertEqual(plan["sha256"], hashlib.sha256(image).hexdigest())
                self.assertEqual(len(plan["sites"]), 1)
                self.assertEqual(path.read_bytes(), image)
            with patch("subprocess.check_output", return_value="llvm test") as decoder:
                planner.prepare([a, b], "llvm-objdump")
                self.assertEqual(decoder.call_count, 1)
            self.assertIsNone(planner.read_cached(Path(str(a) + planner.SUFFIX), "wrong", "llvm test"))


if __name__ == "__main__":
    unittest.main()
