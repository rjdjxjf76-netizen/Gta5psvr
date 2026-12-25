import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import sfo_vr_flag as sfo  # noqa: E402


def build(entries):
    """entries: list of (name, format, bytes)."""
    keys, values, index = b"", b"", b""
    for name, fmt, value in entries:
        index += sfo.ENTRY.pack(len(keys), fmt, len(value), len(value), len(values))
        keys += name + b"\x00"
        values += value
    key_table = sfo.HEADER.size + len(index)
    data_table = key_table + len(keys)
    header = sfo.HEADER.pack(sfo.MAGIC, 0x101, key_table, data_table, len(entries))
    return header + index + keys + values


def sample(attribute=0x00000802):
    return build([(b"APP_VER", 0x0204, b"01.00\x00"),
                  (b"ATTRIBUTE", sfo.FORMAT_INT32, struct.pack("<I", attribute)),
                  (b"TITLE_ID", 0x0204, b"CUSA00419\x00")])


class SfoTests(unittest.TestCase):
    def test_require_sets_both_bits(self):
        after = sfo.with_bits(sample(), sfo.COMMANDS["require"])
        self.assertEqual(sfo.read_attribute(after), 0x04004802)

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "param.sfo")
            with open(path, "wb") as handle:
                handle.write(sample())
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(sfo.main(["tool", "show", path]), 0)
                self.assertEqual(sfo.main(["tool", "require", path]), 0)
                self.assertEqual(sfo.main(["tool", "require", path]), 0)
                self.assertEqual(sfo.main(["tool", "nonsense", path]), 2)
            self.assertIn("supported: no", output.getvalue())
            self.assertIn("already set", output.getvalue())
            with open(path, "rb") as handle:
                self.assertEqual(sfo.read_attribute(handle.read()), 0x04004802)

    def test_sets_only_the_bit(self):
        before = sample()
        after = sfo.with_bits(before)
        self.assertEqual(sfo.read_attribute(after), 0x00004802)
        self.assertEqual(len(after), len(before))
        self.assertEqual(sum(a != b for a, b in zip(before, after)), 1)

    def test_file_backup_and_idempotence(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "param.sfo")
            with open(path, "wb") as handle:
                handle.write(sample())
            self.assertTrue(sfo.set_file(path))
            with open(path + ".bak", "rb") as handle:
                self.assertEqual(handle.read(), sample())
            self.assertFalse(sfo.set_file(path))

    def test_never_overwrites_a_backup(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "param.sfo")
            for name in (path, path + ".bak"):
                with open(name, "wb") as handle:
                    handle.write(sample())
            with self.assertRaises(FileExistsError):
                sfo.set_file(path)
            with open(path, "rb") as handle:
                self.assertEqual(handle.read(), sample())

    def test_rejects_bad_input(self):
        bad = [b"", b"nope" + sample()[4:], sample()[:30], sample()[:-4],
               build([(b"APP_VER", 0x0204, b"01.00\x00")]),
               build([(b"ATTRIBUTE", 0x0204, b"abc\x00")])]
        for data in bad:
            with self.assertRaises(sfo.SfoError):
                sfo.read_attribute(data)


if __name__ == "__main__":
    unittest.main()
