import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from prepare_guest_syscalls import (IMAGE_SUFFIX, MANIFEST_SUFFIX, publish,
                                    rewrite_syscalls)


class GuestSyscallImageTests(unittest.TestCase):
    def setUp(self):
        self.image = bytes.fromhex("0f05 90 0f05 0f05")
        self.segments = [(0x1000, 0x1005, 0)]
        self.sites = [{"address": 0x1000, "offset": 0, "bytes": "0f05"},
                      {"address": 0x1003, "offset": 3, "bytes": "0f05"}]

    def test_only_decoded_executable_sites_change(self):
        self.assertEqual(rewrite_syscalls(self.image, self.segments, self.sites),
                         bytes.fromhex("0f0b 90 0f0b 0f05"))
        self.assertEqual(self.image, bytes.fromhex("0f05 90 0f05 0f05"))

    def test_invalid_sites_are_rejected(self):
        for sites in ([self.sites[0], self.sites[0]], list(reversed(self.sites)),
                      [{"address": 0x1005, "offset": 5, "bytes": "0f05"}],
                      [{"address": 0x1000, "offset": 3, "bytes": "0f05"}],
                      [{"address": 0x1000, "offset": 0, "bytes": "0f0b"}],
                      [{"address": 0x1001, "offset": 1, "bytes": "0f05"}]):
            with self.subTest(sites=sites), self.assertRaises(ValueError):
                rewrite_syscalls(self.image, self.segments, sites)

    def test_manifest_binds_both_images_and_preserves_input(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "fixture.so"
            path.write_bytes(self.image)
            translated = rewrite_syscalls(self.image, self.segments, self.sites)
            publish(path, self.image, translated, self.sites, "fixture decoder")
            executable = path.with_name(path.name + IMAGE_SUFFIX)
            manifest = path.with_name(path.name + MANIFEST_SUFFIX)
            data = json.loads(manifest.read_text(encoding="utf-8"))
            self.assertEqual(path.read_bytes(), self.image)
            self.assertEqual(executable.read_bytes(), translated)
            self.assertEqual(data["sha256"], hashlib.sha256(self.image).hexdigest())
            self.assertEqual(data["translated_sha256"], hashlib.sha256(translated).hexdigest())
            self.assertEqual(data["syscalls"], self.sites)
            publish(path, self.image, self.image, [], "fixture decoder")
            self.assertFalse(executable.exists())
            data = json.loads(manifest.read_text(encoding="utf-8"))
            self.assertEqual(data["sha256"], data["translated_sha256"])
            self.assertEqual(data["syscalls"], [])


if __name__ == "__main__":
    unittest.main()
