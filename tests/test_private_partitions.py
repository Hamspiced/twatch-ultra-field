# SPDX-License-Identifier: GPL-3.0-only
import hashlib
from pathlib import Path
import sys
import subprocess
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import verify_private_partitions as profile


def table(entries=profile.EXPECTED, size=0xC00):
    raw = b"".join(profile.ENTRY.pack(
        profile.ENTRY_MAGIC, p.type, p.subtype, p.offset, p.size,
        p.name.encode("ascii").ljust(16, b"\0"), p.flags) for p in entries)
    raw += profile.MD5_MAGIC + hashlib.md5(raw, usedforsecurity=False).digest()
    return raw.ljust(size, b"\xff")


class PrivatePartitionTests(unittest.TestCase):
    def test_sdr_guard_remains_active_with_python_optimization(self):
        tools = Path(__file__).resolve().parents[1] / "tools"
        program = (
            "import sys; sys.path.insert(0, sys.argv[1]); "
            "from verify_sdr_profile import require; "
            "require(False, 'resource-check-rejected')"
        )
        result = subprocess.run([sys.executable, "-O", "-c", program, str(tools)],
                                capture_output=True, text=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("ValueError: resource-check-rejected", result.stderr)

    def test_source_layout(self):
        path = Path(__file__).resolve().parents[1] / "config/partitions-private.csv"
        self.assertEqual(profile.validate_csv(path), profile.EXPECTED)

    def test_both_supported_binary_lengths(self):
        for length in (0xC00, 0x1000):
            with self.subTest(length=length):
                self.assertEqual(profile.validate_binary(table(size=length)), profile.EXPECTED)

    def test_renamed_coredump_rejected_by_subtype(self):
        entries = profile.EXPECTED + (
            profile.Partition("ordinary", 1, 3, 0xFF0000, 0x10000),)
        with self.assertRaisesRegex(ValueError, "Coredump"):
            profile.validate_binary(table(entries))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "partitions.csv"
            path.write_text("ordinary,data,0x03,0xFF0000,0x10000,\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "Coredump"):
                profile.validate_csv(path)

    def test_changed_layout_or_flags_rejected(self):
        first = profile.EXPECTED[0]
        variants = (
            profile.Partition(first.name, first.type, first.subtype, first.offset, first.size - 0x1000),
            profile.Partition(first.name, first.type, first.subtype, first.offset + 0x1000, first.size),
            profile.Partition(first.name, first.type, first.subtype, first.offset, first.size, 1),
        )
        for changed in variants:
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                profile.validate_binary(table((changed,) + profile.EXPECTED[1:]))

    def test_missing_or_corrupt_md5_rejected(self):
        offset = len(profile.EXPECTED) * profile.ENTRY.size
        for index in (offset, offset + 16):
            data = bytearray(table())
            data[index] ^= 1
            with self.subTest(index=index), self.assertRaises(ValueError):
                profile.validate_binary(bytes(data))
        data = table()[:offset].ljust(0xC00, b"\xff")
        with self.assertRaisesRegex(ValueError, "Missing partition MD5"):
            profile.validate_binary(data)

    def test_entries_or_hidden_bytes_after_md5_rejected(self):
        offset = (len(profile.EXPECTED) + 1) * profile.ENTRY.size
        data = bytearray(table())
        data[offset:offset + profile.ENTRY.size] = data[:profile.ENTRY.size]
        with self.assertRaisesRegex(ValueError, "after MD5"):
            profile.validate_binary(bytes(data))
        data = bytearray(table())
        data[-1] = 0
        with self.assertRaisesRegex(ValueError, "Hidden entries"):
            profile.validate_binary(bytes(data))

    def test_truncated_oversized_or_bad_labels_rejected(self):
        for data in (b"", table()[:-1], table(size=0x1020)):
            with self.subTest(length=len(data)), self.assertRaises(ValueError):
                profile.validate_binary(data)
        data = bytearray(table())
        data[12:28] = b"x" * 16
        offset = len(profile.EXPECTED) * profile.ENTRY.size
        data[offset + 16:offset + 32] = hashlib.md5(data[:offset], usedforsecurity=False).digest()
        with self.assertRaisesRegex(ValueError, "Unterminated"):
            profile.validate_binary(bytes(data))


if __name__ == "__main__":
    unittest.main()
