import runpy
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

planner = runpy.run_path(sys.argv.pop(1))
decode_absolute_mov = planner["decode_absolute_mov"]
emit_absolute_load = planner["emit_absolute_load"]


class GuestGsPlanTests(unittest.TestCase):
    def test_scan_checks_syscall_bytes_in_executable_segment(self):
        disassembly = " 1000: 0f 05\tsyscall\n 1002: 90\tnop\n"
        with patch("subprocess.check_output", return_value=disassembly):
            scan = planner["analyze"]
            sites, syscalls = scan("llvm-objdump", Path("fixture.so"), b"\x0f\x05\x90",
                                   [(0x1000, 0x1003, 0)], "")
            self.assertEqual(sites, [])
            self.assertEqual(syscalls, [
                {"address": 0x1000, "offset": 0, "bytes": "0f05", "instruction": "syscall"},
            ])
            with self.assertRaisesRegex(ValueError, "decoder bytes differ"):
                scan("llvm-objdump", Path("fixture.so"), b"\x90\x90",
                     [(0x1000, 0x1002, 0)], "")

    def test_nterp_boundary_requires_matching_redecoded_load(self):
        encoding = bytes.fromhex("67f065488b3c25d8000000")
        disassembly = " 201984: 65 48 8b 3c 25 d8 00 00 00\tmovq\t%gs:0xd8, %rdi\n"
        with patch("subprocess.check_output", return_value=disassembly) as decoder:
            address, instruction, _ = planner["nterp_instruction"](
                "llvm-objdump", Path("libart.so"), 0x201982, encoding
            )
        self.assertEqual((address, instruction), (0x201984, encoding[2:]))
        self.assertIn("--start-address=2103680", decoder.call_args.args[0])
        with patch("subprocess.check_output", return_value=disassembly.replace("d8", "d0")):
            with self.assertRaisesRegex(ValueError, "cannot confirm"):
                planner["nterp_instruction"]("llvm-objdump", Path("libart.so"), 0x201982, encoding)

    def test_load_with_extended_register_and_negative_offset(self):
        encoding = bytes.fromhex("654c8b0425f8ffffff")
        self.assertEqual(
            decode_absolute_mov(encoding),
            {"operation": "load", "register": 8, "displacement": -8},
        )

    def test_store_with_stack_pointer_operand(self):
        encoding = bytes.fromhex("6548892425d8000000")
        self.assertEqual(
            decode_absolute_mov(encoding),
            {"operation": "store", "register": 4, "displacement": 216},
        )

    def test_other_instruction_forms_are_not_labeled_as_mov64(self):
        for encoding in ("6548833c25f005000000", "65674c8b30", "67f065488b0425d8000000"):
            with self.subTest(encoding=encoding):
                self.assertIsNone(decode_absolute_mov(bytes.fromhex(encoding)))


    def test_emit_load_via_windows_static_tls(self):
        operand = decode_absolute_mov(bytes.fromhex("654c8b2425f8ffffff"))
        self.assertEqual(
            emit_absolute_load(operand, tls_index=3, base_offset=32),
            bytes.fromhex("654c8b242558000000 4d8ba42418000000 "
                          "4d8ba42420000000 4d8ba424f8ffffff"),
        )

    def test_emit_rejects_stack_pointer_destination(self):
        operand = decode_absolute_mov(bytes.fromhex("65488b242500000000"))
        with self.assertRaises(ValueError):
            emit_absolute_load(operand, tls_index=0, base_offset=0)


    def test_load_patch_branches_to_thunk_and_resumes_after_original_instruction(self):
        encoding = bytes.fromhex("65488b042510000000")
        patch, thunk = planner["build_absolute_load_patch"](encoding, 0x1000, 0x2000, 3, 32)
        self.assertEqual(patch, bytes.fromhex("e9fb0f000090909090"))
        self.assertEqual(thunk[:-5], emit_absolute_load(decode_absolute_mov(encoding), 3, 32))
        self.assertEqual(thunk[-5], 0xE9)
        self.assertEqual(0x2000 + len(thunk) + int.from_bytes(thunk[-4:], "little", signed=True),
                         0x1000 + len(encoding))

    def test_load_patch_rejects_out_of_range_thunk(self):
        encoding = bytes.fromhex("65488b042500000000")
        with self.assertRaisesRegex(ValueError, "rel32"):
            planner["build_absolute_load_patch"](encoding, 0x1000, 0x100000000, 3, 32)


if __name__ == "__main__":
    unittest.main()
